#import "carbon_controls.h"

#include "carbon_dialogs.h"
#include "fonts.h"
#include "../log.h"

#include <math.h>

enum {
    D_EOL = 0,
    D_DRAW = 4,
    D_WIDTH = 8,
    D_HITTEST = 12,
    D_FLAGS = 16,
    D_NWIDTH = 24,
    D_TEXTWIDTH = 28,
    D_SIZE = 32,
};

enum { F_AUTOSCROLL = 0, F_BUFFERING = 1, F_OUTLINE = 2, F_INLINE = 3, F_WHITE = 4, F_USE_INLINE = 5, F_INLINE_SCROLL = 6,
       F_IDLE_TIMER_BIT = 7 };

enum { MODE_FONT = 1, MODE_FACE = 2, MODE_SIZE = 4, MODE_COLOR = 8, MODE_ALL = 15, MODE_ADDSIZE = 16, MODE_TOGGLE = 32 };

enum { SEL_FIND = 0, SEL_HILITE = 1, SEL_DRAW = -1, SEL_CARET = -2 };

enum { MAX_TEXT = 32767 };

struct tstyle {
    int16_t font;
    uint8_t face;
    int16_t size;
    uint16_t rgb[3];
};

struct truns {
    int n, cap;
    int32_t *start;
    struct tstyle *st;
};

struct te_host {
    uint32_t te;
    int shown;
    int outlined;
    uint32_t pre, post;
    uint32_t timer;
    uint32_t control;
    int16_t frame[4];
    int box, last_empty;
    struct te_host *next;
};

static struct te_host *records;
static uint32_t scrap_h;
static int32_t scrap_len;
static uint32_t hook_dotext, hook_recalc, hook_findword;
static uint32_t def_eol, def_draw, def_width, def_hittest, def_nwidth, def_textwidth, def_findword, def_recalc, def_dotext,
    def_clickloop, def_timer;
static uint8_t word_redraw;
static uint8_t word_table[256];

static uint32_t RL(uint32_t te, uint32_t off) { return gr32(gr32(te) + off); }
static void WL(uint32_t te, uint32_t off, uint32_t v) { gw32(gr32(te) + off, v); }
static int16_t R16(uint32_t te, uint32_t off) { return (int16_t)gr16(gr32(te) + off); }
static void W16(uint32_t te, uint32_t off, int32_t v) { gw16(gr32(te) + off, (uint16_t)v); }
static void rrect(uint32_t te, uint32_t off, int16_t r[4]) { memcpy(r, g2h(gr32(te) + off), 8); }
static void wrect(uint32_t te, uint32_t off, const int16_t r[4]) { memcpy(g2h(gr32(te) + off), r, 8); }

static struct te_host *host_of(uint32_t te)
{
    for (struct te_host *h = records; h; h = h->next) {
        if (h->te == te) return h;
    }
    return NULL;
}

int te_valid(uint32_t te) { return te && host_of(te) && gr32(te); }

static uint32_t te_for_ptr(uint32_t p)
{
    for (struct te_host *h = records; h; h = h->next) {
        if (gr32(h->te) == p) return h->te;
    }
    return 0;
}

static int32_t tlen(uint32_t te)
{
    int32_t n = R16(te, TE_LENGTH);
    return n < 0 ? 0 : n;
}

static uint32_t tptr(uint32_t te)
{
    uint32_t h = RL(te, TE_HTEXT);
    return h ? gr32(h) : 0;
}

static uint8_t tbyte(uint32_t te, int32_t o)
{
    uint32_t p = tptr(te);
    return p ? gr8(p + (uint32_t)o) : 0;
}

static uint32_t dispatch_hook(uint32_t te, uint32_t off)
{
    uint32_t d = RL(te, TE_DISPATCH);
    return d && gr32(d) ? gr32(gr32(d) + off) : 0;
}

static uint32_t features(uint32_t te) { return dispatch_hook(te, D_FLAGS); }

static int feature_on(uint32_t te, int bit) { return (features(te) >> bit) & 1; }

static int styled(uint32_t te) { return R16(te, TE_TXSIZE) == -1; }

static uint32_t style_handle(uint32_t te) { return styled(te) ? RL(te, TE_TXFONT) : 0; }

static uint32_t style_rec(uint32_t te)
{
    uint32_t h = style_handle(te);
    return h ? gr32(h) : 0;
}

static int port_drawable(uint32_t port)
{
    if (!ctl_port_valid(port)) return 0;
    uint32_t w = s32_window_for_port(port);
    if (!w) return 1;
    struct cwindow *cw = carbon_window(w);
    return cw && cw->visible && !cw->disposed;
}

static struct hiobject *te_control(uint32_t te)
{
    struct te_host *h = host_of(te);
    return h && h->control ? ctl_live(h->control) : NULL;
}

static int te_drawable(uint32_t te) { return !te_control(te) && port_drawable(RL(te, TE_INPORT)); }

struct fi_cache {
    int16_t font, face, size;
    int16_t info[4];
};
static struct fi_cache fi_cache[64];
static int fi_count;

static void font_info(uint32_t port, int16_t font, int16_t face, int16_t size, int16_t out[4])
{
    for (int k = 0; k < fi_count; ++k) {
        if (fi_cache[k].font == font && fi_cache[k].face == face && fi_cache[k].size == size) {
            memcpy(out, fi_cache[k].info, 8);
            return;
        }
    }
    uint32_t old = ctl_current_port();
    uint32_t cur = ctl_port_valid(port) ? port : old;
    if (cur != old) ctl_set_current_port(cur);
    int16_t f0, fa0, s0, m0;
    ctl_port_text(cur, &f0, &fa0, &s0, &m0);
    ctl_port_set_text(cur, font, (int16_t)(uint8_t)face, size, -1);
    uint32_t buf = gcalloc(1, 8);
    DG("_GetFontInfo", buf);
    memcpy(out, g2h(buf), 8);
    gfree(buf);
    ctl_port_set_text(cur, f0, fa0, s0, -1);
    if (cur != old) ctl_set_current_port(old);
    if (!ctl_port_valid(cur)) return;
    struct fi_cache *e = &fi_cache[fi_count < 64 ? fi_count++ : 63];
    e->font = font;
    e->face = face;
    e->size = size;
    memcpy(e->info, out, 8);
}

static void style_metrics(uint32_t port, const struct tstyle *s, int16_t *height, int16_t *ascent)
{
    int16_t fi[4];
    font_info(port, s->font, s->face, s->size, fi);
    if (height) *height = (int16_t)(fi[0] + fi[1] + fi[3]);
    if (ascent) *ascent = fi[0];
}

static int style_eq(const struct tstyle *a, const struct tstyle *b)
{
    return a->font == b->font && a->face == b->face && a->size == b->size && !memcmp(a->rgb, b->rgb, 6);
}

static void runs_free(struct truns *r)
{
    free(r->start);
    free(r->st);
    memset(r, 0, sizeof(*r));
}

static void runs_push(struct truns *r, int32_t start, const struct tstyle *st)
{
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 8;
        r->start = realloc(r->start, sizeof(*r->start) * (size_t)r->cap);
        r->st = realloc(r->st, sizeof(*r->st) * (size_t)r->cap);
    }
    r->start[r->n] = start;
    r->st[r->n] = *st;
    ++r->n;
}

static void mono_style(uint32_t te, struct tstyle *s)
{
    memset(s, 0, sizeof(*s));
    s->font = R16(te, TE_TXFONT);
    s->face = gr8(gr32(te) + TE_TXFACE);
    s->size = R16(te, TE_TXSIZE);
}

static void read_ste(uint32_t e, struct tstyle *s)
{
    s->font = (int16_t)gr16(e + 6);
    s->face = gr8(e + 8);
    s->size = (int16_t)gr16(e + 10);
    memcpy(s->rgb, g2h(e + 12), 6);
}

static void runs_load(uint32_t te, struct truns *r)
{
    memset(r, 0, sizeof(*r));
    uint32_t sp = style_rec(te);
    struct tstyle def;
    mono_style(te, &def);
    if (def.size < 0) def.size = 12;
    if (!sp) {
        runs_push(r, 0, &def);
        return;
    }
    int n = (int16_t)gr16(sp);
    int nst = (int16_t)gr16(sp + 2);
    uint32_t tab = gr32(sp + 4), tp = tab ? gr32(tab) : 0;
    uint32_t sz = s32_handle_size(style_handle(te));
    for (int k = 0; k < n && 20 + 4 * (uint32_t)k + 4 <= sz; ++k) {
        int32_t start = (int16_t)gr16(sp + 20 + 4 * (uint32_t)k);
        int idx = (int16_t)gr16(sp + 22 + 4 * (uint32_t)k);
        struct tstyle s = def;
        if (tp && idx >= 0 && idx < nst) read_ste(tp + 18 * (uint32_t)idx, &s);
        runs_push(r, start, &s);
    }
    if (!r->n) runs_push(r, 0, &def);
}

static void runs_normalize(struct truns *r, int32_t len)
{
    if (!r->n) return;
    struct truns out = {0};
    for (int k = 0; k < r->n; ++k) {
        int32_t s = r->start[k] < 0 ? 0 : r->start[k];
        int32_t e = k + 1 < r->n ? r->start[k + 1] : len;
        if (e <= s && !(len == 0 && k == r->n - 1 && out.n == 0)) continue;
        if (out.n && style_eq(&out.st[out.n - 1], &r->st[k])) continue;
        runs_push(&out, out.n ? s : 0, &r->st[k]);
    }
    if (!out.n) runs_push(&out, 0, &r->st[r->n - 1]);
    out.start[0] = 0;
    runs_free(r);
    *r = out;
}

static int runs_index(const struct truns *r, int32_t o, int32_t len)
{
    if (o >= len) return r->n - 1;
    int k = 0;
    while (k + 1 < r->n && r->start[k + 1] <= o) ++k;
    return k;
}

static void lh_store(uint32_t te, const struct truns *r, const int32_t *starts, int nlines);

static void runs_store(uint32_t te, struct truns *r)
{
    uint32_t sh = style_handle(te);
    if (!sh) return;
    int32_t len = tlen(te);
    runs_normalize(r, len);
    struct tstyle *tab = calloc((size_t)r->n, sizeof(*tab));
    int *counts = calloc((size_t)r->n, sizeof(int)), *index = calloc((size_t)r->n, sizeof(int));
    int nst = 0;
    for (int k = 0; k < r->n; ++k) {
        int j = 0;
        while (j < nst && !style_eq(&tab[j], &r->st[k])) ++j;
        if (j == nst) tab[nst++] = r->st[k];
        ++counts[j];
        index[k] = j;
    }
    s32_handle_resize(sh, 20 + 4 * ((uint32_t)r->n + 1));
    uint32_t sp = gr32(sh);
    uint32_t th = gr32(sp + 4);
    if (!th) {
        th = s32_handle_new(0, 1);
        gw32(gr32(sh) + 4, th);
    }
    s32_handle_resize(th, 18 * (uint32_t)nst);
    sp = gr32(sh);
    uint32_t tp = gr32(th);
    uint32_t port = RL(te, TE_INPORT);
    for (int j = 0; j < nst; ++j) {
        uint32_t e = tp + 18 * (uint32_t)j;
        int16_t h = 0, a = 0;
        style_metrics(port, &tab[j], &h, &a);
        tp = gr32(th);
        e = tp + 18 * (uint32_t)j;
        gw16(e, (uint16_t)counts[j]);
        gw16(e + 2, (uint16_t)h);
        gw16(e + 4, (uint16_t)a);
        gw16(e + 6, (uint16_t)tab[j].font);
        gw8(e + 8, tab[j].face);
        gw8(e + 9, 0);
        gw16(e + 10, (uint16_t)tab[j].size);
        memcpy(g2h(e + 12), tab[j].rgb, 6);
    }
    sp = gr32(sh);
    gw16(sp, (uint16_t)r->n);
    gw16(sp + 2, (uint16_t)nst);
    for (int k = 0; k < r->n; ++k) {
        gw16(sp + 20 + 4 * (uint32_t)k, (uint16_t)r->start[k]);
        gw16(sp + 22 + 4 * (uint32_t)k, (uint16_t)index[k]);
    }
    gw16(sp + 20 + 4 * (uint32_t)r->n, (uint16_t)(len + 1));
    gw16(sp + 22 + 4 * (uint32_t)r->n, 0);
    free(tab);
    free(counts);
    free(index);
}

static void runs_splice(struct truns *r, int32_t old_len, int32_t a, int32_t b, const struct truns *ins, int32_t n)
{
    struct truns out = {0};
    for (int k = 0; k < r->n; ++k) {
        if (r->start[k] < a) runs_push(&out, r->start[k], &r->st[k]);
    }
    if (ins && n > 0) {
        for (int k = 0; k < ins->n; ++k) {
            if (ins->start[k] >= n) break;
            runs_push(&out, a + (ins->start[k] < 0 ? 0 : ins->start[k]), &ins->st[k]);
        }
    }
    for (int k = 0; k < r->n; ++k) {
        int32_t s = r->start[k], e = k + 1 < r->n ? r->start[k + 1] : old_len;
        if (e > b || (k == r->n - 1 && s >= b)) {
            int32_t from = s > b ? s : b;
            if (from < e || (k == r->n - 1)) runs_push(&out, from - b + a + n, &r->st[k]);
        }
    }
    if (!out.n) runs_push(&out, 0, ins && ins->n ? &ins->st[0] : &r->st[0]);
    runs_free(r);
    *r = out;
    runs_normalize(r, old_len - (b - a) + n);
}

static void runs_split(struct truns *r, int32_t o, int32_t len)
{
    if (o <= 0 || o >= len) return;
    int k = runs_index(r, o, len);
    if (r->start[k] == o) return;
    struct tstyle s = r->st[k];
    runs_push(r, o, &s);
    for (int j = r->n - 1; j > k + 1; --j) {
        r->start[j] = r->start[j - 1];
        r->st[j] = r->st[j - 1];
    }
    r->start[k + 1] = o;
    r->st[k + 1] = s;
}

static void style_at(uint32_t te, int32_t o, struct tstyle *out)
{
    if (!styled(te)) {
        mono_style(te, out);
        return;
    }
    struct truns r;
    runs_load(te, &r);
    *out = r.st[runs_index(&r, o, tlen(te))];
    runs_free(&r);
}

static uint32_t null_rec(uint32_t te)
{
    uint32_t sp = style_rec(te);
    uint32_t nh = sp ? gr32(sp + 16) : 0;
    return nh ? gr32(nh) : 0;
}

static int null_get(uint32_t te, struct tstyle *out)
{
    uint32_t np = null_rec(te);
    uint32_t sh = np ? gr32(np + 4) : 0;
    uint32_t p = sh ? gr32(sh) : 0;
    if (!p || (int16_t)gr16(p) < 1 || s32_handle_size(sh) < 22) return 0;
    out->font = (int16_t)gr16(p + 2 + 8);
    out->face = gr8(p + 2 + 10);
    out->size = (int16_t)gr16(p + 2 + 12);
    memcpy(out->rgb, g2h(p + 2 + 14), 6);
    return 1;
}

static void null_set(uint32_t te, const struct tstyle *s)
{
    uint32_t np = null_rec(te);
    if (!np) return;
    uint32_t sh = gr32(np + 4);
    if (!sh) {
        sh = s32_handle_new(22, 1);
        gw32(null_rec(te) + 4, sh);
    }
    s32_handle_resize(sh, 22);
    uint32_t p = gr32(sh);
    memset(g2h(p), 0, 22);
    gw16(p, 1);
    int16_t h = 0, a = 0;
    style_metrics(RL(te, TE_INPORT), s, &h, &a);
    p = gr32(sh);
    gw16(p + 2 + 4, (uint16_t)h);
    gw16(p + 2 + 6, (uint16_t)a);
    gw16(p + 2 + 8, (uint16_t)s->font);
    gw8(p + 2 + 10, s->face);
    gw16(p + 2 + 12, (uint16_t)s->size);
    memcpy(g2h(p + 2 + 14), s->rgb, 6);
}

static void null_clear(uint32_t te)
{
    uint32_t np = null_rec(te);
    uint32_t sh = np ? gr32(np + 4) : 0;
    if (sh && gr32(sh)) {
        s32_handle_resize(sh, 2);
        gw16(gr32(sh), 0);
    }
}

struct pctx {
    uint32_t port, old;
    int16_t font, face, size, mode;
    uint16_t fg[3];
};

static void pctx_begin(struct pctx *c, uint32_t te)
{
    c->old = ctl_current_port();
    c->port = te ? RL(te, TE_INPORT) : c->old;
    if (!ctl_port_valid(c->port)) c->port = c->old;
    if (c->port != c->old) ctl_set_current_port(c->port);
    ctl_port_text(c->port, &c->font, &c->face, &c->size, &c->mode);
    ctl_port_fg(c->port, c->fg);
}

static void pctx_end(struct pctx *c)
{
    ctl_port_set_text(c->port, c->font, c->face, c->size, c->mode);
    ctl_port_set_fg(c->port, c->fg);
    if (c->port != c->old) ctl_set_current_port(c->old);
}

static void pctx_style(struct pctx *c, uint32_t te, const struct tstyle *s, int color)
{
    int16_t mode = styled(te) ? -1 : R16(te, TE_TXMODE);
    ctl_port_set_text(c->port, s->font, (int16_t)s->face, s->size, mode);
    if (color && styled(te)) ctl_port_set_fg(c->port, s->rgb);
}

static int default_widths(uint32_t te)
{
    uint32_t tw = dispatch_hook(te, D_TEXTWIDTH), w = dispatch_hook(te, D_WIDTH), nw = dispatch_hook(te, D_NWIDTH);
    return (!tw || tw == def_textwidth) && (!w || w == def_width) && (!nw || nw == def_nwidth);
}

static int16_t hook_width(uint32_t te, int32_t offset, int32_t len)
{
    uint32_t hook = dispatch_hook(te, D_TEXTWIDTH);
    if (!hook) hook = def_textwidth;
    uint32_t args[5] = {(uint32_t)len, (uint32_t)offset, tptr(te), gr32(te), te};
    return (int16_t)(uint16_t)cpu_call(hook, args, 5);
}

static void measure_piece(uint32_t te, int32_t s, int32_t e, int32_t base, int32_t *pos)
{
    int32_t n = e - s;
    if (n <= 0) return;
    if (default_widths(te)) {
        uint32_t locs = gcalloc((size_t)n + 1, 2);
        DG("_MeasureText", (uint32_t)n, tptr(te) + (uint32_t)s, locs);
        for (int32_t i = 1; i <= n; ++i) pos[i] = base + (int16_t)gr16(locs + 2 * (uint32_t)i);
        gfree(locs);
        return;
    }
    for (int32_t i = 1; i <= n; ++i) pos[i] = base + hook_width(te, s, i);
}

static int32_t *measure(uint32_t te, int32_t a, int32_t b)
{
    if (b < a) b = a;
    int32_t *pos = calloc((size_t)(b - a) + 1, sizeof(int32_t));
    if (b == a) return pos;
    struct pctx c;
    pctx_begin(&c, te);
    if (styled(te)) {
        struct truns r;
        runs_load(te, &r);
        int32_t len = tlen(te);
        for (int k = runs_index(&r, a, len); k < r.n; ++k) {
            int32_t s = r.start[k] > a ? r.start[k] : a, e = k + 1 < r.n ? r.start[k + 1] : len;
            if (e > b) e = b;
            if (s >= b) break;
            if (e <= s) continue;
            pctx_style(&c, te, &r.st[k], 0);
            measure_piece(te, s, e, pos[s - a], pos + (s - a));
        }
        runs_free(&r);
    } else {
        struct tstyle s;
        mono_style(te, &s);
        pctx_style(&c, te, &s, 0);
        measure_piece(te, a, b, 0, pos);
    }
    pctx_end(&c);
    return pos;
}

static int32_t width_of(uint32_t te, int32_t a, int32_t b)
{
    int32_t *p = measure(te, a, b);
    int32_t w = p[b > a ? b - a : 0];
    free(p);
    return w;
}

static int is_eol(uint32_t te, uint8_t ch)
{
    uint32_t hook = dispatch_hook(te, D_EOL);
    if (!hook || hook == def_eol) return ch == 0x0D;
    uint32_t args[3] = {(uint32_t)(int32_t)(int8_t)ch, gr32(te), te};
    return (uint8_t)cpu_call(hook, args, 3) != 0;
}

static int white(uint8_t b) { return b == ' ' || b == '\t'; }

static int32_t line_end(uint32_t te, int32_t ls, int32_t len, int16_t width, int cr_only)
{
    int32_t se = ls;
    uint32_t p = tptr(te);
    while (se < len && !is_eol(te, gr8(p + (uint32_t)se))) {
        ++se;
        p = tptr(te);
    }
    int32_t seg = se < len ? se + 1 : len;
    if (cr_only) return seg;
    int32_t *pos = measure(te, ls, se);
    if (pos[se - ls] <= width) {
        free(pos);
        return seg;
    }
    int32_t q = ls;
    for (int32_t k = ls; k <= se; ++k) {
        if (pos[k - ls] <= width) q = k;
        else break;
    }
    free(pos);
    p = tptr(te);
    int32_t after = q;
    while (after < se && white(gr8(p + (uint32_t)after))) ++after;
    if (after >= se) return seg;
    if (hook_findword && hook_findword != def_findword) {
        uint32_t out = gcalloc(1, 4);
        uint32_t args[6] = {(uint32_t)q, 12, gr32(te), te, out, out + 2};
        cpu_call(hook_findword, args, 6);
        int32_t ws = gr16(out);
        gfree(out);
        if (ws > ls && ws <= after) return ws;
        return q > ls ? q : ls + 1;
    }
    for (int32_t b = after; b > ls; --b) {
        if (white(gr8(p + (uint32_t)b - 1)) && (b == len || !white(gr8(p + (uint32_t)b)))) return b;
    }
    return q > ls ? q : ls + 1;
}

static void lh_store(uint32_t te, const struct truns *r, const int32_t *starts, int nlines)
{
    uint32_t sp = style_rec(te);
    if (!sp) return;
    uint32_t lh = gr32(sp + 8);
    if (!lh) {
        lh = s32_handle_new(0, 1);
        gw32(style_rec(te) + 8, lh);
    }
    s32_handle_resize(lh, 4 * ((uint32_t)nlines + 1));
    int32_t len = tlen(te);
    uint32_t port = RL(te, TE_INPORT);
    int16_t *heights = calloc((size_t)r->n, sizeof(int16_t)), *ascents = calloc((size_t)r->n, sizeof(int16_t));
    for (int k = 0; k < r->n; ++k) style_metrics(port, &r->st[k], &heights[k], &ascents[k]);
    for (int n = 0; n <= nlines; ++n) {
        int32_t ls = n < nlines ? starts[n] : len, le = n < nlines ? starts[n + 1] : len;
        int16_t h = 0, a = 0;
        if (le <= ls) {
            int k = runs_index(r, ls > 0 ? ls - 1 : 0, len);
            h = heights[k];
            a = ascents[k];
        } else {
            for (int k = runs_index(r, ls, len); k < r->n && r->start[k] < le; ++k) {
                if (heights[k] > h) h = heights[k];
                if (ascents[k] > a) a = ascents[k];
            }
        }
        uint32_t e = gr32(lh) + 4 * (uint32_t)n;
        gw16(e, (uint16_t)h);
        gw16(e + 2, (uint16_t)a);
    }
    free(heights);
    free(ascents);
}

static void recalc(uint32_t te)
{
    int32_t len = tlen(te);
    int16_t dest[4];
    rrect(te, TE_DEST, dest);
    struct te_host *h = host_of(te);
    int16_t width = (int16_t)(dest[3] - dest[1] - (h && h->box ? 1 : 2));
    int cr_only = R16(te, TE_CRONLY) < 0;
    int cap = 16, n = 0;
    int32_t *starts = malloc(sizeof(int32_t) * (size_t)cap);
    int32_t ls = 0;
    while (ls < len) {
        int32_t le = line_end(te, ls, len, width, cr_only);
        if (n + 2 >= cap) starts = realloc(starts, sizeof(int32_t) * (size_t)(cap *= 2));
        starts[n++] = ls;
        if (le <= ls) le = ls + 1;
        ls = le;
    }
    if (h) h->last_empty = len > 0 && is_eol(te, tbyte(te, len - 1));
    if (n > 16000) n = 16000;
    starts[n] = len;
    s32_handle_resize(te, TE_LINESTARTS + 2 * ((uint32_t)n + 1));
    W16(te, TE_NLINES, n);
    for (int k = 0; k <= n; ++k) W16(te, TE_LINESTARTS + 2 * (uint32_t)k, starts[k]);
    if (styled(te)) {
        struct truns r;
        runs_load(te, &r);
        lh_store(te, &r, starts, n);
        runs_free(&r);
    }
    free(starts);
}

static int nlines(uint32_t te)
{
    int n = R16(te, TE_NLINES);
    struct te_host *h = host_of(te);
    if (n >= 1 && h && h->last_empty) ++n;
    return n < 1 ? 1 : n;
}

static int32_t lstart(uint32_t te, int n)
{
    int last = R16(te, TE_NLINES);
    return R16(te, TE_LINESTARTS + 2 * (uint32_t)(n < last ? n : last));
}

static int line_of(uint32_t te, int32_t o)
{
    int n = nlines(te), k = 0;
    while (k + 1 < n && lstart(te, k + 1) <= o) ++k;
    return k;
}

static int16_t line_height(uint32_t te, int n)
{
    int16_t lh = R16(te, TE_LINEHEIGHT);
    if (lh >= 0 || !styled(te)) return lh;
    uint32_t sp = style_rec(te);
    uint32_t t = sp ? gr32(sp + 8) : 0;
    if (!t || s32_handle_size(t) < 4 * ((uint32_t)n + 1)) return 0;
    return (int16_t)gr16(gr32(t) + 4 * (uint32_t)n);
}

static int16_t line_ascent(uint32_t te, int n)
{
    int16_t a = R16(te, TE_ASCENT);
    if (a >= 0 || !styled(te)) return a;
    uint32_t sp = style_rec(te);
    uint32_t t = sp ? gr32(sp + 8) : 0;
    if (!t || s32_handle_size(t) < 4 * ((uint32_t)n + 1)) return 0;
    return (int16_t)gr16(gr32(t) + 4 * (uint32_t)n + 2);
}

static int32_t line_top(uint32_t te, int n)
{
    int32_t top = R16(te, TE_DEST);
    for (int k = 0; k < n; ++k) top += line_height(te, k);
    return top;
}

static int32_t visible_end(uint32_t te, int n)
{
    int32_t ls = lstart(te, n), le = n + 1 <= nlines(te) ? lstart(te, n + 1) : tlen(te);
    uint32_t p = tptr(te);
    struct te_host *h = host_of(te);
    int box = h && h->box;
    while (le > ls && ((!box && white(gr8(p + (uint32_t)le - 1))) || gr8(p + (uint32_t)le - 1) == 0x0D)) --le;
    return le;
}

static int32_t line_left(uint32_t te, int n)
{
    int16_t dest[4];
    rrect(te, TE_DEST, dest);
    int16_t just = R16(te, TE_JUST);
    struct te_host *host = host_of(te);
    int margin = host && host->box ? 0 : 1;
    if (just != -1 && just != 1) return dest[1] + margin;
    int32_t w = width_of(te, lstart(te, n), visible_end(te, n));
    if (just == -1) return dest[3] - w;
    return dest[1] + margin + (int32_t)floor((dest[3] - dest[1] - w) / 2.0);
}

static int32_t text_height(uint32_t te, int first, int last)
{
    int n = nlines(te);
    if (first > last) {
        int t = first;
        first = last;
        last = t;
    }
    int counted = n;
    int32_t len = tlen(te);
    if (n > 1 && lstart(te, n - 1) == len && len > 0) counted = n - 1;
    int32_t h = 0;
    for (int k = first < 1 ? 0 : first - 1; k < last && k < counted; ++k) h += line_height(te, k);
    return h;
}

static void point_of(uint32_t te, int32_t o, int32_t *h, int32_t *v)
{
    int32_t len = tlen(te);
    if (o < 0) o = 0;
    if (o > len) o = len;
    int n = line_of(te, o);
    int32_t ls = lstart(te, n);
    *h = line_left(te, n) + width_of(te, ls, o);
    *v = line_top(te, n) + line_height(te, n);
}

static int32_t offset_on_line(uint32_t te, int n, int32_t h, int past)
{
    int32_t ls = lstart(te, n), len = tlen(te);
    int last = n + 1 >= nlines(te);
    int32_t le = last ? len : lstart(te, n + 1) - 1;
    if (!last && past && !is_eol(te, tbyte(te, le))) ++le;
    if (le < ls) le = ls;
    int32_t left = line_left(te, n);
    int32_t *pos = measure(te, ls, le);
    int32_t best = ls, dist = INT32_MAX;
    for (int32_t k = ls; k <= le; ++k) {
        int32_t d = abs(left + pos[k - ls] - h);
        if (d < dist) {
            dist = d;
            best = k;
        }
    }
    free(pos);
    return best;
}

static int line_at_v(uint32_t te, int32_t v)
{
    int n = nlines(te);
    int32_t top = R16(te, TE_DEST);
    for (int k = 0; k < n; ++k) {
        top += line_height(te, k);
        if (top > v) return k;
    }
    return n - 1;
}

static int32_t offset_at(uint32_t te, int32_t v, int32_t h, int past)
{
    struct hiobject *control = te_control(te);
    if (control) {
        CGPoint origin = ctl_view(control)->frame.origin;
        return ctl_text_index(control, CGPointMake(h - origin.x, v - origin.y));
    }
    int n = line_at_v(te, v);
    if (hook_dotext && hook_dotext != def_dotext) {
        uint32_t out = gcalloc(1, 8);
        gw16(gr32(te) + TE_SELPOINT, (uint16_t)v);
        gw16(gr32(te) + TE_SELPOINT + 2, (uint16_t)h);
        int32_t ls = lstart(te, n), le = n + 1 < nlines(te) ? lstart(te, n + 1) : tlen(te);
        uint32_t args[6] = {gr32(te), (uint32_t)ls, (uint32_t)le, (uint32_t)SEL_FIND & 0xFFFF, out, out + 4};
        cpu_call(hook_dotext, args, 6);
        int32_t r = (int16_t)gr16(out + 4);
        gfree(out);
        return r < 0 ? 0 : r > tlen(te) ? tlen(te) : r;
    }
    if (v <= R16(te, TE_DEST)) return 0;
    if (v >= line_top(te, n) + line_height(te, n)) return tlen(te);
    return offset_on_line(te, n, h, past);
}

static int hilite_last(uint32_t te, int32_t a, int32_t b)
{
    int last = line_of(te, b);
    return b > a && b == lstart(te, last) && last > line_of(te, a) ? last - 1 : last;
}

static void line_rect(uint32_t te, int n, int32_t a, int32_t b, int16_t out[4])
{
    int last = n + 1 >= nlines(te);
    int32_t ls = lstart(te, n), le = last ? tlen(te) : lstart(te, n + 1);
    int32_t from = a > ls ? a : ls, to = b < le ? b : le;
    int32_t left = line_left(te, n);
    int32_t *pos = measure(te, ls, to > from ? to : from);
    int16_t dest[4];
    rrect(te, TE_DEST, dest);
    out[0] = (int16_t)line_top(te, n);
    out[2] = (int16_t)(out[0] + line_height(te, n));
    out[1] = from == ls && b >= le && !last ? dest[1] : (int16_t)(left + pos[from - ls]);
    out[3] = b >= le ? dest[3] : (int16_t)(left + pos[to - ls]);
    free(pos);
}

static void invoke_rect_hook(uint32_t te, uint32_t field, const int16_t r[4])
{
    uint32_t hook = RL(te, field);
    uint32_t g = dg_rect(r);
    if (hook) {
        uint32_t args[2] = {g, gr32(te)};
        cpu_call(hook, args, 2);
    } else {
        uint32_t mode = DG0("_LMGetHiliteMode");
        if (field == TE_HIGHHOOK) DG("_LMSetHiliteMode", mode & 0x7F);
        DG("_InvertRect", g);
        DG("_LMSetHiliteMode", mode);
    }
    gfree(g);
}

struct clip_save {
    struct qrgn *saved;
    uint32_t port;
};

static void clip_push(struct clip_save *s, uint32_t port, const int16_t r[4], const struct qrgn *extra)
{
    s->port = port;
    s->saved = wm_rgn_new();
    ctl_port_get_clip(port, s->saved);
    struct qrgn *c = wm_rgn_new();
    wm_rgn_copy(c, s->saved);
    if (r) wm_rgn_sect_rect(c, r);
    if (extra) wm_rgn_sect(c, extra);
    ctl_port_set_clip(port, c);
    wm_rgn_free(c);
}

static void clip_pop(struct clip_save *s)
{
    ctl_port_set_clip(s->port, s->saved);
    wm_rgn_free(s->saved);
}

static void hilite_range(uint32_t te, int32_t a, int32_t b, int outline)
{
    int last = hilite_last(te, a, b);
    for (int n = line_of(te, a); n <= last; ++n) {
        int16_t r[4];
        line_rect(te, n, a, b, r);
        if (outline) {
            uint32_t g = dg_rect(r);
            DG("_PenMode", 10);
            DG("_FrameRect", g);
            DG("_PenNormal");
            gfree(g);
        } else {
            invoke_rect_hook(te, TE_HIGHHOOK, r);
        }
    }
}

static void caret_rect(uint32_t te, int16_t r[4])
{
    int32_t o = R16(te, TE_SELSTART);
    int n = line_of(te, o);
    int32_t h, v;
    point_of(te, o, &h, &v);
    r[0] = (int16_t)line_top(te, n);
    r[2] = (int16_t)(r[0] + line_height(te, n));
    r[1] = (int16_t)(h - 1);
    r[3] = (int16_t)h;
}

static void update_sel_rect(uint32_t te)
{
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    int16_t r[4];
    if (a == b) {
        caret_rect(te, r);
    } else {
        int first = line_of(te, a), last = hilite_last(te, a, b);
        int32_t ls = lstart(te, last);
        r[0] = (int16_t)line_top(te, first);
        r[1] = (int16_t)(line_left(te, first) + width_of(te, lstart(te, first), a));
        r[2] = (int16_t)(line_top(te, last) + line_height(te, last));
        r[3] = (int16_t)(line_left(te, last) + width_of(te, ls, b));
    }
    wrect(te, TE_SELRECT, r);
}

static void draw_selection(uint32_t te, int outline)
{
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    struct pctx c;
    pctx_begin(&c, te);
    int16_t view[4];
    rrect(te, TE_VIEW, view);
    struct clip_save cs;
    clip_push(&cs, c.port, view, NULL);
    if (hook_dotext && hook_dotext != def_dotext) {
        uint32_t out = gcalloc(1, 8);
        uint32_t args[6] = {gr32(te), (uint32_t)a, (uint32_t)b, (uint32_t)(a == b ? SEL_CARET : SEL_HILITE) & 0xFFFF, out,
                            out + 4};
        cpu_call(hook_dotext, args, 6);
        gfree(out);
    } else if (a == b) {
        int16_t r[4];
        caret_rect(te, r);
        if (outline) {
            uint32_t g = dg_rect(r);
            uint32_t gray = gcalloc(1, 8);
            DG("_PenMode", 10);
            DG("_PenPat", DG("_GetQDGlobalsGray", gray));
            DG("_FrameRect", g);
            DG("_PenNormal");
            gfree(gray);
            gfree(g);
        } else {
            invoke_rect_hook(te, TE_CARETHOOK, r);
        }
    } else {
        hilite_range(te, a, b, outline);
    }
    clip_pop(&cs);
    pctx_end(&c);
}

static void show(uint32_t te, int on)
{
    struct te_host *h = host_of(te);
    if (!h) return;
    struct hiobject *v = te_control(te);
    if (v) {
        int was = h->shown;
        h->shown = on && R16(te, TE_ACTIVE);
        W16(te, TE_CARETSTATE, h->shown ? 0xFF : 0);
        if (on || was) ctl_changed(v, 0);
        return;
    }
    if (h->outlined && on) {
        if (te_drawable(te)) draw_selection(te, 1);
        h->outlined = 0;
    }
    if (h->shown == on) return;
    if (on && (!R16(te, TE_ACTIVE) || !te_drawable(te))) return;
    if (!te_drawable(te)) {
        h->shown = 0;
        return;
    }
    draw_selection(te, 0);
    h->shown = on;
    W16(te, TE_CARETSTATE, on ? 0xFF : 0);
}

static void before_change(uint32_t te)
{
    if (te_control(te)) host_of(te)->shown = 0;
    else show(te, 0);
}

static void draw_lines(uint32_t te, const int16_t area[4])
{
    int n = nlines(te);
    int32_t len = tlen(te);
    struct pctx c;
    pctx_begin(&c, te);
    for (int k = 0; k < n; ++k) {
        int32_t top = line_top(te, k), bottom = top + line_height(te, k);
        if (bottom <= area[0] || top >= area[2]) continue;
        int32_t ls = lstart(te, k), le = k + 1 < n ? lstart(te, k + 1) : len;
        int32_t ve = le;
        while (ve > ls && is_eol(te, tbyte(te, ve - 1))) --ve;
        if (ve <= ls) continue;
        if (hook_dotext && hook_dotext != def_dotext) {
            uint32_t out = gcalloc(1, 8);
            uint32_t args[6] = {gr32(te), (uint32_t)ls, (uint32_t)ve, (uint32_t)SEL_DRAW & 0xFFFF, out, out + 4};
            cpu_call(hook_dotext, args, 6);
            gfree(out);
            continue;
        }
        int32_t left = line_left(te, k);
        int32_t base = top + line_ascent(te, k);
        int32_t *pos = measure(te, ls, ve);
        uint32_t draw = dispatch_hook(te, D_DRAW);
        if (!draw) draw = def_draw;
        struct truns r;
        if (styled(te)) runs_load(te, &r);
        else {
            memset(&r, 0, sizeof(r));
            struct tstyle s;
            mono_style(te, &s);
            runs_push(&r, 0, &s);
        }
        for (int j = runs_index(&r, ls, len); j < r.n; ++j) {
            int32_t s = r.start[j] > ls ? r.start[j] : ls, e = j + 1 < r.n ? r.start[j + 1] : len;
            if (e > ve) e = ve;
            if (s >= ve) break;
            if (e <= s) continue;
            pctx_style(&c, te, &r.st[j], 1);
            DG("_MoveTo", (uint32_t)(left + pos[s - ls]), (uint32_t)base);
            uint32_t args[5] = {(uint32_t)s, (uint32_t)(e - s), tptr(te), gr32(te), te};
            cpu_call(draw, args, 5);
        }
        runs_free(&r);
        free(pos);
    }
    pctx_end(&c);
}

static void update_area(uint32_t te, const int16_t r[4], int erase)
{
    if (!te_drawable(te)) return;
    struct te_host *h = host_of(te);
    int16_t view[4], area[4];
    rrect(te, TE_VIEW, view);
    area[0] = r[0] > view[0] ? r[0] : view[0];
    area[1] = r[1] > view[1] ? r[1] : view[1];
    area[2] = r[2] < view[2] ? r[2] : view[2];
    area[3] = r[3] < view[3] ? r[3] : view[3];
    if (area[2] <= area[0] || area[3] <= area[1]) return;
    struct pctx c;
    pctx_begin(&c, te);
    struct clip_save cs;
    clip_push(&cs, c.port, area, NULL);
    if (erase || feature_on(te, F_WHITE)) {
        uint32_t g = dg_rect(area);
        uint16_t bk[3];
        ctl_port_bk(c.port, bk);
        if (feature_on(te, F_WHITE)) {
            static const uint16_t w[3] = {0xFFFF, 0xFFFF, 0xFFFF};
            ctl_port_set_bk(c.port, w);
        }
        DG("_EraseRect", g);
        if (feature_on(te, F_WHITE)) ctl_port_set_bk(c.port, bk);
        gfree(g);
    }
    draw_lines(te, area);
    if (R16(te, TE_ACTIVE)) {
        draw_selection(te, 0);
        if (h) h->shown = 1;
    } else if (h && feature_on(te, F_OUTLINE)) {
        draw_selection(te, 1);
        h->outlined = 1;
    } else if (h) {
        h->shown = 0;
    }
    clip_pop(&cs);
    pctx_end(&c);
}

static void redraw_from(uint32_t te, int line)
{
    (void)line;
    if (!R16(te, TE_ACTIVE)) return;
    if (te_control(te)) show(te, 1);
    if (!te_drawable(te)) return;
    int16_t view[4];
    rrect(te, TE_VIEW, view);
    show(te, 0);
    update_area(te, view, 1);
}

static void scroll_by(uint32_t te, int16_t dh, int16_t dv)
{
    if (!dh && !dv) return;
    int16_t dest[4];
    rrect(te, TE_DEST, dest);
    int drawable = te_drawable(te);
    if (drawable) show(te, 0);
    dest[0] = (int16_t)(dest[0] + dv);
    dest[2] = (int16_t)(dest[2] + dv);
    dest[1] = (int16_t)(dest[1] + dh);
    dest[3] = (int16_t)(dest[3] + dh);
    wrect(te, TE_DEST, dest);
    if (!drawable) return;
    struct pctx c;
    pctx_begin(&c, te);
    int16_t view[4];
    rrect(te, TE_VIEW, view);
    uint32_t rgn = DG0("_NewRgn");
    uint32_t g = dg_rect(view);
    DG("_ScrollRect", g, (uint32_t)(int32_t)dh, (uint32_t)(int32_t)dv, rgn);
    gfree(g);
    struct qrgn *exposed = wm_rgn_new();
    wm_rgn_read(rgn, exposed);
    DG("_DisposeRgn", rgn);
    pctx_end(&c);
    int16_t box[4];
    wm_rgn_bounds(exposed, box);
    if (!wm_rgn_empty(exposed)) {
        pctx_begin(&c, te);
        struct clip_save cs;
        clip_push(&cs, c.port, view, exposed);
        uint32_t eg = dg_rect(box);
        DG("_EraseRect", eg);
        gfree(eg);
        draw_lines(te, box);
        clip_pop(&cs);
        pctx_end(&c);
    }
    wm_rgn_free(exposed);
    if (R16(te, TE_ACTIVE)) show(te, 1);
}

static void pin_scroll(uint32_t te, int32_t dh, int32_t dv)
{
    int16_t dest[4], view[4];
    rrect(te, TE_DEST, dest);
    rrect(te, TE_VIEW, view);
    if (dv < 0) {
        int32_t bottom = dest[0] + text_height(te, 1, nlines(te));
        int32_t room = bottom - view[2];
        if (room < 0) room = 0;
        if (-dv > room) dv = -room;
    } else if (dv > 0) {
        int32_t room = view[0] - dest[0];
        if (room < 0) room = 0;
        if (dv > room) dv = room;
    }
    if (dh < 0) {
        int32_t room = dest[3] - view[3];
        if (room < 0) room = 0;
        if (-dh > room) dh = -room;
    } else if (dh > 0) {
        int32_t room = view[1] - dest[1];
        if (room < 0) room = 0;
        if (dh > room) dh = room;
    }
    scroll_by(te, (int16_t)dh, (int16_t)dv);
}

void te_sel_view(uint32_t te)
{
    if (!feature_on(te, F_AUTOSCROLL)) return;
    int32_t o = R16(te, TE_SELSTART);
    int n = line_of(te, o);
    int32_t top = line_top(te, n), bottom = top + line_height(te, n), h, v;
    point_of(te, o, &h, &v);
    int16_t view[4];
    rrect(te, TE_VIEW, view);
    int32_t dv = 0, dh = 0;
    if (top < view[0]) dv = view[0] - top;
    else if (bottom > view[2]) dv = view[2] - bottom;
    if (h < view[1]) dh = view[1] - h;
    else if (h > view[3]) dh = view[3] - h;
    scroll_by(te, (int16_t)dh, (int16_t)dv);
}

static void tell_recalc_hook(uint32_t te, int32_t at, int32_t change)
{
    if (!hook_recalc || hook_recalc == def_recalc) return;
    uint32_t out = gcalloc(1, 8);
    gw16(out, (uint16_t)lstart(te, line_of(te, at)));
    gw16(out + 2, (uint16_t)at);
    gw16(out + 4, (uint16_t)(at + (change > 0 ? change : 0)));
    uint32_t args[5] = {gr32(te), (uint32_t)(change < 0 ? -change : change), out, out + 2, out + 4};
    cpu_call(hook_recalc, args, 5);
    gfree(out);
}

static void changed(uint32_t te, int32_t at, int32_t change)
{
    tell_recalc_hook(te, at, change);
    int before = line_of(te, at);
    recalc(te);
    update_sel_rect(te);
    redraw_from(te, before > 0 ? before - 1 : 0);
    te_sel_view(te);
}

static void set_text_bytes(uint32_t te, int32_t start, int32_t end, const uint8_t *bytes, int32_t n)
{
    int32_t len = tlen(te);
    uint32_t h = RL(te, TE_HTEXT);
    int32_t now = len - (end - start) + n;
    if ((uint32_t)now > s32_handle_size(h)) s32_handle_resize(h, (uint32_t)now);
    uint8_t *p = g2h(gr32(h));
    memmove(p + start + n, p + end, (size_t)(len - end));
    if (n) memcpy(p + start, bytes, (size_t)n);
    if ((uint32_t)now < s32_handle_size(h)) s32_handle_resize(h, (uint32_t)now);
    W16(te, TE_LENGTH, now);
}

static void replace_styled(uint32_t te, int32_t start, int32_t end, const uint8_t *bytes, int32_t n, const struct truns *ins)
{
    int32_t old = tlen(te);
    struct truns r;
    int s = styled(te);
    if (s) runs_load(te, &r);
    set_text_bytes(te, start, end, bytes, n);
    if (s) {
        runs_splice(&r, old, start, end, ins, n);
        runs_store(te, &r);
        runs_free(&r);
    }
}

static void insertion_style(uint32_t te, int32_t at, struct tstyle *out)
{
    if (null_get(te, out)) return;
    style_at(te, at > 0 ? at - 1 : 0, out);
}

static void insert_plain(uint32_t te, int32_t start, int32_t end, const uint8_t *bytes, int32_t n, const struct tstyle *st)
{
    struct truns ins = {0};
    if (styled(te)) {
        struct tstyle s;
        if (st) s = *st;
        else insertion_style(te, start, &s);
        runs_push(&ins, 0, &s);
    }
    replace_styled(te, start, end, bytes, n, styled(te) ? &ins : NULL);
    runs_free(&ins);
}

static void set_sel(uint32_t te, int32_t a, int32_t b)
{
    W16(te, TE_SELSTART, a);
    W16(te, TE_SELEND, b);
}

static void delete_range(uint32_t te, int32_t a, int32_t b, int set_null)
{
    if (b <= a) return;
    if (set_null && styled(te)) {
        struct tstyle s;
        style_at(te, a, &s);
        null_set(te, &s);
    }
    replace_styled(te, a, b, NULL, 0, NULL);
}

static void ensure_defaults(void);

static uint32_t new_dispatch(void)
{
    ensure_defaults();
    uint32_t d = s32_handle_new(D_SIZE, 1);
    uint32_t p = gr32(d);
    gw32(p + D_EOL, def_eol);
    gw32(p + D_DRAW, def_draw);
    gw32(p + D_WIDTH, def_width);
    gw32(p + D_HITTEST, def_hittest);
    gw32(p + D_NWIDTH, def_nwidth);
    gw32(p + D_TEXTWIDTH, def_textwidth);
    return d;
}

static uint32_t ensure_scrap(void)
{
    if (!scrap_h) scrap_h = s32_handle_new(0, 1);
    return scrap_h;
}

static void port_style(uint32_t port, struct tstyle *s, int16_t *mode)
{
    int16_t font = 0, face = 0, size = 0;
    uint16_t fg[3] = {0, 0, 0};
    ctl_port_text(port, &font, &face, &size, mode);
    ctl_port_fg(port, fg);
    *s = (struct tstyle){font, (uint8_t)face, size, {fg[0], fg[1], fg[2]}};
}

uint32_t te_new_record(uint32_t port, const int16_t dest[4], const int16_t view[4], int is_styled)
{
    ensure_defaults();
    ensure_scrap();
    uint32_t te = s32_handle_new(TE_LINESTARTS + 4, 1);
    if (!te) return 0;
    wrect(te, TE_DEST, dest);
    wrect(te, TE_VIEW, view);
    WL(te, TE_CLICKLOOP, def_clickloop);
    W16(te, TE_JUST, 0);
    WL(te, TE_HTEXT, s32_handle_new(0, 1));
    WL(te, TE_DISPATCH, new_dispatch());
    WL(te, TE_INPORT, port);
    int16_t mode = 0;
    struct tstyle s;
    port_style(port, &s, &mode);
    struct te_host *h = calloc(1, sizeof(*h));
    h->te = te;
    h->next = records;
    records = h;
    if (is_styled) {
        W16(te, TE_TXSIZE, -1);
        W16(te, TE_LINEHEIGHT, -1);
        W16(te, TE_ASCENT, -1);
        W16(te, TE_TXMODE, mode);
        uint32_t sh = s32_handle_new(28, 1);
        uint32_t tab = s32_handle_new(18, 1), lh = s32_handle_new(8, 1), nul = s32_handle_new(8, 1);
        uint32_t ns = s32_handle_new(2, 1);
        gw32(gr32(nul) + 4, ns);
        uint32_t sp = gr32(sh);
        gw32(sp + 4, tab);
        gw32(sp + 8, lh);
        gw32(sp + 16, nul);
        WL(te, TE_TXFONT, sh);
        struct truns r = {0};
        runs_push(&r, 0, &s);
        runs_store(te, &r);
        runs_free(&r);
    } else {
        W16(te, TE_TXFONT, s.font);
        gw8(gr32(te) + TE_TXFACE, s.face);
        W16(te, TE_TXMODE, mode);
        W16(te, TE_TXSIZE, s.size);
        int16_t fi[4];
        font_info(port, s.font, s.face, s.size, fi);
        W16(te, TE_LINEHEIGHT, fi[0] + fi[1] + fi[3]);
        W16(te, TE_ASCENT, fi[0]);
    }
    recalc(te);
    update_sel_rect(te);
    return te;
}

static void dispose_handle(uint32_t h)
{
    if (h) s32_handle_dispose(h);
}

void te_dispose(uint32_t te)
{
    struct te_host **link = &records;
    while (*link && (*link)->te != te) link = &(*link)->next;
    if (!*link) return;
    struct te_host *h = *link;
    *link = h->next;
    if (h->timer) DG("_RemoveEventLoopTimer", h->timer);
    free(h);
    if (!gr32(te)) return;
    uint32_t sh = style_handle(te);
    if (sh && gr32(sh)) {
        uint32_t sp = gr32(sh);
        uint32_t nul = gr32(sp + 16);
        if (nul && gr32(nul)) dispose_handle(gr32(gr32(nul) + 4));
        dispose_handle(nul);
        dispose_handle(gr32(sp + 4));
        dispose_handle(gr32(sp + 8));
        dispose_handle(sh);
    }
    dispose_handle(RL(te, TE_HTEXT));
    dispose_handle(RL(te, TE_DISPATCH));
    s32_handle_dispose(te);
}

void te_set_text(uint32_t te, const uint8_t *bytes, int32_t length)
{
    if (length < 0) length = 0;
    if (length > MAX_TEXT) length = MAX_TEXT;
    if (styled(te)) {
        struct truns r;
        runs_load(te, &r);
        struct tstyle first = r.st[0];
        int16_t mode;
        runs_free(&r);
        if (!length || !tlen(te)) port_style(RL(te, TE_INPORT), &first, &mode);
        set_text_bytes(te, 0, tlen(te), bytes, length);
        struct truns one = {0};
        runs_push(&one, 0, &first);
        runs_store(te, &one);
        runs_free(&one);
        null_clear(te);
    } else {
        set_text_bytes(te, 0, tlen(te), bytes, length);
    }
    struct te_host *h = host_of(te);
    if (h) h->shown = 0;
    set_sel(te, length, length);
    recalc(te);
    update_sel_rect(te);
}

void te_set_select(uint32_t te, int32_t a, int32_t b)
{
    int32_t len = tlen(te);
    if (a < 0) a = 0;
    if (b < 0) b = 0;
    if (a > len) a = len;
    if (b > len) b = len;
    if (a > b) {
        int32_t t = a;
        a = b;
        b = t;
    }
    before_change(te);
    set_sel(te, a, b);
    update_sel_rect(te);
    if (R16(te, TE_ACTIVE)) show(te, 1);
}

static void replace_selection(uint32_t te, const uint8_t *bytes, int32_t n, const struct tstyle *st)
{
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    if (tlen(te) - (b - a) + n > MAX_TEXT) return;
    before_change(te);
    insert_plain(te, a, b, bytes, n, st);
    null_clear(te);
    set_sel(te, a + n, a + n);
    changed(te, a, n - (b - a));
}

void te_replace_range(uint32_t te, int32_t start, int32_t end, const uint8_t *bytes, int32_t n)
{
    int32_t len = tlen(te);
    if (start < 0) start = 0;
    if (end > len) end = len;
    if (end < start) end = start;
    if (len - (end - start) + n > MAX_TEXT) n = MAX_TEXT - (len - (end - start));
    before_change(te);
    struct tstyle s;
    style_at(te, start, &s);
    insert_plain(te, start, end, bytes, n, styled(te) ? &s : NULL);
    changed(te, start, n - (end - start));
}

void te_key(uint32_t te, uint8_t ch)
{
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND), len = tlen(te);
    switch (ch) {
    case 0x08:
        if (a == b && a == 0) return;
        before_change(te);
        if (a == b) delete_range(te, a - 1, a, 1), a -= 1;
        else delete_range(te, a, b, 1);
        set_sel(te, a, a);
        changed(te, a, -1);
        return;
    case 0x7F:
        if (a == b && b >= len) return;
        before_change(te);
        if (a == b) delete_range(te, a, a + 1, 1);
        else delete_range(te, a, b, 1);
        set_sel(te, a, a);
        changed(te, a, -1);
        return;
    case 0x1C:
    case 0x1D: {
        int32_t to = a == b ? (ch == 0x1C ? a - 1 : a + 1) : (ch == 0x1C ? a : b);
        te_set_select(te, to, to);
        te_sel_view(te);
        return;
    }
    case 0x1E:
    case 0x1F: {
        int32_t o = ch == 0x1E ? a : b;
        int n = line_of(te, o);
        int32_t h, v, to;
        point_of(te, o, &h, &v);
        if (a != b) to = o;
        else if (ch == 0x1E) to = n == 0 ? 0 : offset_on_line(te, n - 1, h, 0);
        else to = n + 1 >= nlines(te) ? len : offset_on_line(te, n + 1, h, 0);
        te_set_select(te, to, to);
        te_sel_view(te);
        return;
    }
    default:
        replace_selection(te, &ch, 1, NULL);
        return;
    }
}

static int word_char(uint8_t b) { return word_table[b]; }

static int char_class(uint8_t b) { return b <= 0x20 ? 0 : word_char(b) ? 1 : 2; }

static void default_word(uint32_t te, int32_t o, int32_t *ws, int32_t *we)
{
    int32_t len = tlen(te);
    if (!len) {
        *ws = *we = 0;
        return;
    }
    if (o > len) o = len;
    if (o < 0) o = 0;
    int32_t i = o >= len ? len - 1 : o;
    if (o > 0 && (o >= len || char_class(tbyte(te, o)) != 1) && char_class(tbyte(te, o - 1)) == 1) i = o - 1;
    int c = char_class(tbyte(te, i));
    if (c == 2) {
        *ws = i;
        *we = i + 1;
        return;
    }
    int32_t s = i, e = i + 1;
    while (s > 0 && char_class(tbyte(te, s - 1)) == c) --s;
    while (e < len && char_class(tbyte(te, e)) == c) ++e;
    *ws = s;
    *we = e;
}

static void find_word(uint32_t te, int32_t o, int caller, int32_t *ws, int32_t *we)
{
    if (hook_findword && hook_findword != def_findword) {
        uint32_t out = gcalloc(1, 4);
        uint32_t args[6] = {(uint32_t)o, (uint32_t)caller, gr32(te), te, out, out + 2};
        cpu_call(hook_findword, args, 6);
        *ws = gr16(out);
        *we = gr16(out + 2);
        gfree(out);
        return;
    }
    default_word(te, o, ws, we);
}

static int (*click_hook)(uint32_t te, int16_t v, int16_t h);

void te_set_click_hook(int (*hook)(uint32_t te, int16_t v, int16_t h)) { click_hook = hook; }

static void global_to_local(uint32_t port, double gh, double gv, int32_t *h, int32_t *v)
{
    uint32_t old = ctl_current_port();
    if (ctl_port_valid(port)) ctl_set_current_port(port);
    uint32_t pt = gcalloc(1, 4);
    gw16(pt, (uint16_t)(int16_t)lround(gv));
    gw16(pt + 2, (uint16_t)(int16_t)lround(gh));
    DG("_GlobalToLocal", pt);
    *v = (int16_t)gr16(pt);
    *h = (int16_t)gr16(pt + 2);
    gfree(pt);
    ctl_set_current_port(old);
}

static void click_select(uint32_t te, int32_t anchor_a, int32_t anchor_b, int32_t o, int words)
{
    int32_t a, b;
    if (words) {
        int32_t ws, we;
        find_word(te, o, 8, &ws, &we);
        a = anchor_a < ws ? anchor_a : ws;
        b = anchor_b > we ? anchor_b : we;
    } else {
        a = anchor_a < o ? anchor_a : o;
        b = anchor_a > o ? anchor_a : o;
    }
    if (a != R16(te, TE_SELSTART) || b != R16(te, TE_SELEND)) te_set_select(te, a, b);
}

void te_click(uint32_t te, int16_t v, int16_t h, int extend)
{
    if (click_hook) click_hook(te, v, h);
    int32_t o = offset_at(te, v, h, extend);
    struct carbon_input *in = carbon_input_state();
    uint32_t now = DG0("_TickCount");
    int dbl = in->click_count >= 2 && (int32_t)(now - RL(te, TE_CLICKTIME)) < (int32_t)DG0("_GetDblTime");
    null_clear(te);
    int32_t ss = R16(te, TE_SELSTART), se = R16(te, TE_SELEND);
    int32_t anchor_a, anchor_b;
    if (extend) {
        int32_t anchor = abs(o - ss) > abs(o - se) ? ss : se;
        anchor_a = anchor_b = anchor;
        if (dbl) {
            int32_t ws, we;
            find_word(te, anchor, 4, &ws, &we);
            anchor_a = ss < ws ? ss : ws;
            anchor_b = se > we ? se : we;
        }
    } else if (dbl) {
        find_word(te, o, 4, &anchor_a, &anchor_b);
    } else {
        anchor_a = anchor_b = o;
    }
    click_select(te, anchor_a, anchor_b, o, dbl);
    gw16(gr32(te) + TE_SELPOINT, (uint16_t)v);
    gw16(gr32(te) + TE_SELPOINT + 2, (uint16_t)h);
    W16(te, TE_CLICKLOC, o);
    for (;;) {
        uint32_t loop = RL(te, TE_CLICKLOOP);
        if (loop) {
            uint32_t p = gr32(te);
            if (!(uint8_t)cpu_call(loop, &p, 1)) break;
        }
        if (!te_valid(te)) return;
        struct track_event e;
        int k = carbon_track_next(1, 0.05, 0, 0, &e);
        if (k == TRACK_TIMEOUT) continue;
        if (k == TRACK_CANCEL || k == TRACK_MODIFIERS) continue;
        if (k == TRACK_MOVED || k == TRACK_DRAGGED || k == TRACK_UP || k == TRACK_RELEASED) {
            int32_t lh, lv;
            global_to_local(RL(te, TE_INPORT), e.h, e.v, &lh, &lv);
            int32_t o2 = lv == v && lh == h ? o : offset_at(te, lv, lh, 1);
            click_select(te, anchor_a, anchor_b, o2, dbl);
            gw16(gr32(te) + TE_SELPOINT, (uint16_t)lv);
            gw16(gr32(te) + TE_SELPOINT + 2, (uint16_t)lh);
        }
        if (k == TRACK_UP || k == TRACK_RELEASED || k == TRACK_DOWN) break;
    }
    WL(te, TE_CLICKTIME, DG0("_TickCount"));
    update_sel_rect(te);
}

void te_activate(uint32_t te, int on)
{
    struct te_host *h = host_of(te);
    if (on) {
        W16(te, TE_ACTIVE, 1);
        if (h && h->outlined && te_drawable(te)) {
            draw_selection(te, 1);
            h->outlined = 0;
        }
        show(te, 1);
        if (feature_on(te, F_IDLE_TIMER_BIT) && h && !h->timer) {
            uint32_t slot = gcalloc(1, 4);
            double interval = DG0("_GetCaretTime") / 60.0;
            if (interval <= 0) interval = 0.5;
            uint64_t bits;
            memcpy(&bits, &interval, 8);
            uint32_t args[8] = {DG0("_GetMainEventLoop"), (uint32_t)bits, (uint32_t)(bits >> 32), (uint32_t)bits,
                                (uint32_t)(bits >> 32), def_timer, te, slot};
            uint32_t fn = bridge_lookup("_InstallEventLoopTimer");
            if (fn) cpu_call(fn, args, 8);
            h->timer = gr32(slot);
            gfree(slot);
        }
    } else {
        show(te, 0);
        W16(te, TE_ACTIVE, 0);
        if (h && feature_on(te, F_OUTLINE) && te_drawable(te)) {
            draw_selection(te, 1);
            h->outlined = 1;
        }
        if (h && h->timer) {
            DG("_RemoveEventLoopTimer", h->timer);
            h->timer = 0;
        }
    }
}

static void blink(uint32_t te)
{
    if (!R16(te, TE_ACTIVE) || R16(te, TE_SELSTART) != R16(te, TE_SELEND)) return;
    uint32_t now = DG0("_TickCount");
    uint32_t caret = DG0("_GetCaretTime");
    if (now - RL(te, TE_CARETTIME) < caret) return;
    WL(te, TE_CARETTIME, now);
    struct te_host *h = host_of(te);
    if (!h || (!te_control(te) && !te_drawable(te))) return;
    if (h->shown) show(te, 0);
    else show(te, 1);
}

void te_idle(uint32_t te)
{
    if (feature_on(te, F_IDLE_TIMER_BIT)) return;
    blink(te);
}

void te_update(uint32_t te, const int16_t r[4])
{
    struct hiobject *v = te_control(te);
    if (v) ctl_changed(v, 0);
    else update_area(te, r, 0);
}

void te_redraw_selection(uint32_t te)
{
    struct te_host *h = host_of(te);
    if (!h) return;
    h->shown = 0;
    if (R16(te, TE_ACTIVE)) show(te, 1);
}

int32_t te_length(uint32_t te) { return tlen(te); }

uint32_t te_text_handle(uint32_t te) { return RL(te, TE_HTEXT); }

static void scrap_put(const uint8_t *bytes, int32_t n)
{
    uint32_t h = ensure_scrap();
    s32_handle_resize(h, (uint32_t)(n > 0 ? n : 0));
    if (n > 0) memcpy(g2h(gr32(h)), bytes, (size_t)n);
    scrap_len = n > 0 ? n : 0;
}

static uint32_t style_scrap(uint32_t te, int32_t a, int32_t b);

static void desk_put(uint32_t te, int32_t a, int32_t b)
{
    DG0("_ClearCurrentScrap");
    uint32_t slot = gcalloc(1, 4);
    DG("_GetCurrentScrap", slot);
    uint32_t scrap = gr32(slot);
    gfree(slot);
    uint32_t text = gmemdup(g2h(tptr(te) + (uint32_t)a), (size_t)(b - a));
    DG("_PutScrapFlavor", scrap, 'TEXT', 0, (uint32_t)(b - a), text);
    gfree(text);
    uint32_t st = style_scrap(te, a, b);
    if (st) {
        DG("_PutScrapFlavor", scrap, 'styl', 0, s32_handle_size(st), gr32(st));
        s32_handle_dispose(st);
    }
}

void te_copy(uint32_t te)
{
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    if (a >= b) {
        scrap_put(NULL, 0);
        return;
    }
    uint8_t *tmp = malloc((size_t)(b - a));
    memcpy(tmp, g2h(tptr(te) + (uint32_t)a), (size_t)(b - a));
    scrap_put(tmp, b - a);
    free(tmp);
    if (styled(te)) desk_put(te, a, b);
}

void te_delete(uint32_t te)
{
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    if (a >= b) return;
    before_change(te);
    delete_range(te, a, b, 1);
    set_sel(te, a, a);
    changed(te, a, -(b - a));
}

void te_cut(uint32_t te)
{
    te_copy(te);
    te_delete(te);
}

void te_paste(uint32_t te)
{
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    uint32_t h = ensure_scrap();
    int32_t n = scrap_len;
    if ((uint32_t)n > s32_handle_size(h)) n = (int32_t)s32_handle_size(h);
    if (n <= 0) return;
    uint8_t *tmp = malloc((size_t)n);
    memcpy(tmp, g2h(gr32(h)), (size_t)n);
    struct tstyle s;
    if (styled(te)) style_at(te, a < b ? a : (a > 0 ? a - 1 : 0), &s);
    replace_selection(te, tmp, n, styled(te) ? &s : NULL);
    free(tmp);
}

void te_set_rects(uint32_t te, const int16_t dest[4], const int16_t view[4])
{
    wrect(te, TE_DEST, dest);
    wrect(te, TE_VIEW, view);
    recalc(te);
    update_sel_rect(te);
}

void te_set_font(uint32_t te, int16_t font, int16_t face, int16_t size)
{
    if (styled(te)) return;
    W16(te, TE_TXFONT, font);
    gw8(gr32(te) + TE_TXFACE, (uint8_t)face);
    W16(te, TE_TXSIZE, size);
    int16_t fi[4];
    font_info(RL(te, TE_INPORT), font, face, size, fi);
    W16(te, TE_LINEHEIGHT, fi[0] + fi[1] + fi[3]);
    W16(te, TE_ASCENT, fi[0]);
    recalc(te);
    update_sel_rect(te);
}

int32_t te_text_height(uint32_t te) { return text_height(te, 1, nlines(te)); }

int32_t te_wrapped_height(uint32_t port, const uint8_t *text, int32_t n, int16_t width, int16_t font, int16_t face,
                          int16_t size)
{
    int16_t r[4] = {0, 0, 1000, width};
    uint32_t te = te_new_record(port, r, r, 0);
    if (!te) return 0;
    te_set_font(te, font, face, size);
    te_set_text(te, text, n);
    int32_t h = te_text_height(te);
    te_dispose(te);
    return h;
}

void te_set_tsmte_hooks(uint32_t te, uint32_t *pre, uint32_t *post, int which)
{
    struct te_host *h = host_of(te);
    if (!h) return;
    if (which == 8 && pre) {
        uint32_t old = h->pre;
        h->pre = *pre;
        *pre = old;
    }
    if (which == 9 && post) {
        uint32_t old = h->post;
        h->post = *post;
        *post = old;
    }
}

void te_tsmte_procs(uint32_t te, uint32_t *pre, uint32_t *post)
{
    struct te_host *h = host_of(te);
    *pre = h ? h->pre : 0;
    *post = h ? h->post : 0;
}

static void read_scrap_runs(uint32_t hst, int32_t n, uint32_t port, struct truns *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t p = hst ? gr32(hst) : 0;
    if (!p) return;
    int count = (int16_t)gr16(p);
    uint32_t size = s32_handle_size(hst);
    for (int k = 0; k < count && 2 + 20 * (uint32_t)(k + 1) <= size; ++k) {
        uint32_t e = p + 2 + 20 * (uint32_t)k;
        struct tstyle s;
        s.font = (int16_t)gr16(e + 8);
        s.face = gr8(e + 10);
        s.size = (int16_t)gr16(e + 12);
        memcpy(s.rgb, g2h(e + 14), 6);
        int32_t start = (int32_t)gr32(e);
        if (out->n && start <= out->start[out->n - 1]) start = out->start[out->n - 1];
        runs_push(out, start, &s);
    }
    (void)n;
    (void)port;
}

static uint32_t style_scrap(uint32_t te, int32_t a, int32_t b)
{
    if (!styled(te)) return 0;
    struct truns r;
    runs_load(te, &r);
    int32_t len = tlen(te);
    struct truns sel = {0};
    if (a >= b) {
        struct tstyle s;
        insertion_style(te, a, &s);
        runs_push(&sel, 0, &s);
    } else {
        for (int k = runs_index(&r, a, len); k < r.n; ++k) {
            int32_t s = r.start[k] > a ? r.start[k] : a;
            if (s >= b) break;
            runs_push(&sel, s - a, &r.st[k]);
        }
    }
    runs_free(&r);
    uint32_t h = s32_handle_new(2 + 20 * (uint32_t)sel.n, 1);
    uint32_t port = RL(te, TE_INPORT);
    for (int k = 0; k < sel.n; ++k) {
        int16_t lh = 0, asc = 0;
        style_metrics(port, &sel.st[k], &lh, &asc);
        uint32_t e = gr32(h) + 2 + 20 * (uint32_t)k;
        gw32(e, (uint32_t)sel.start[k]);
        gw16(e + 4, (uint16_t)lh);
        gw16(e + 6, (uint16_t)asc);
        gw16(e + 8, (uint16_t)sel.st[k].font);
        gw8(e + 10, sel.st[k].face);
        gw16(e + 12, (uint16_t)sel.st[k].size);
        memcpy(g2h(e + 14), sel.st[k].rgb, 6);
    }
    gw16(gr32(h), (uint16_t)sel.n);
    runs_free(&sel);
    return h;
}

static void style_insert(uint32_t te, int32_t at_a, int32_t at_b, const uint8_t *bytes, int32_t n, uint32_t hst)
{
    struct truns ins;
    read_scrap_runs(hst, n, RL(te, TE_INPORT), &ins);
    if (!ins.n) {
        insert_plain(te, at_a, at_b, bytes, n, NULL);
    } else {
        replace_styled(te, at_a, at_b, bytes, n, &ins);
    }
    runs_free(&ins);
}

static int in_range(int32_t v, int32_t lo, int32_t hi) { return v >= lo && v < hi; }

static void apply_style(struct tstyle *s, int16_t mode, const struct tstyle *ns, uint8_t toggle_face, int toggle_off)
{
    if (mode & MODE_FONT) s->font = ns->font;
    if (mode & MODE_FACE) {
        if (mode & MODE_TOGGLE) s->face = toggle_off ? (uint8_t)(s->face & ~toggle_face) : (uint8_t)(s->face | toggle_face);
        else s->face = ns->face;
    }
    if (mode & MODE_ADDSIZE) {
        int32_t v = s->size + ns->size;
        s->size = (int16_t)(v < 1 ? 1 : v > 32767 ? 32767 : v);
    } else if (mode & MODE_SIZE) {
        s->size = ns->size;
    }
    if (mode & MODE_COLOR) memcpy(s->rgb, ns->rgb, 6);
}

static void read_textstyle(uint32_t g, struct tstyle *s)
{
    memset(s, 0, sizeof(*s));
    if (!g) return;
    s->font = (int16_t)gr16(g);
    s->face = gr8(g + 2);
    s->size = (int16_t)gr16(g + 4);
    memcpy(s->rgb, g2h(g + 6), 6);
}

static void write_textstyle(uint32_t g, const struct tstyle *s, int16_t mode)
{
    if (!g) return;
    if (mode & MODE_FONT) gw16(g, (uint16_t)s->font);
    if (mode & MODE_FACE) gw8(g + 2, s->face);
    if (mode & MODE_SIZE) gw16(g + 4, (uint16_t)s->size);
    if (mode & MODE_COLOR) memcpy(g2h(g + 6), s->rgb, 6);
}

static void restyle_done(uint32_t te, int redraw)
{
    if (!redraw) return;
    recalc(te);
    update_sel_rect(te);
    redraw_from(te, 0);
}

static void set_style(uint32_t te, int16_t mode, const struct tstyle *ns, int redraw)
{
    if (!styled(te)) return;
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND), len = tlen(te);
    struct truns r;
    runs_load(te, &r);
    uint8_t toggle_face = ns->face;
    int toggle_off = 0;
    if ((mode & MODE_TOGGLE) && (mode & MODE_FACE)) {
        toggle_off = 1;
        if (a >= b) {
            struct tstyle s;
            insertion_style(te, a, &s);
            toggle_off = (s.face & toggle_face) == toggle_face;
        } else {
            for (int k = runs_index(&r, a, len); k < r.n && r.start[k] < b; ++k) {
                if ((r.st[k].face & toggle_face) != toggle_face) toggle_off = 0;
            }
        }
    }
    if (a >= b) {
        struct tstyle s;
        if (!null_get(te, &s)) style_at(te, a, &s);
        apply_style(&s, mode, ns, toggle_face, toggle_off);
        null_set(te, &s);
        runs_free(&r);
        return;
    }
    runs_split(&r, a, len);
    runs_split(&r, b, len);
    for (int k = 0; k < r.n; ++k) {
        if (in_range(r.start[k], a, b)) apply_style(&r.st[k], mode, ns, toggle_face, toggle_off);
    }
    runs_store(te, &r);
    runs_free(&r);
    restyle_done(te, redraw);
}

static int attr_eq(const struct tstyle *a, const struct tstyle *b, int16_t mode)
{
    if ((mode & MODE_FONT) && a->font != b->font) return 0;
    if ((mode & MODE_FACE) && a->face != b->face) return 0;
    if ((mode & MODE_SIZE) && a->size != b->size) return 0;
    if ((mode & MODE_COLOR) && memcmp(a->rgb, b->rgb, 6)) return 0;
    return 1;
}

static void use_style_scrap(uint32_t te, int32_t start, int32_t end, uint32_t hst, int redraw)
{
    if (!styled(te) || !hst || !gr32(hst)) return;
    int32_t len = tlen(te);
    if (start < 0) start = 0;
    if (end > len) end = len;
    if (end <= start) return;
    struct truns sc;
    read_scrap_runs(hst, end - start, RL(te, TE_INPORT), &sc);
    if (!sc.n) return;
    struct truns r;
    runs_load(te, &r);
    runs_split(&r, start, len);
    runs_split(&r, end, len);
    for (int k = 0; k < sc.n; ++k) {
        int32_t s = start + sc.start[k], e = k + 1 < sc.n ? start + sc.start[k + 1] : end;
        if (s < start) s = start;
        if (e > end) e = end;
        if (e <= s) continue;
        runs_split(&r, s, len);
        runs_split(&r, e, len);
        for (int j = 0; j < r.n; ++j) {
            if (in_range(r.start[j], s, e)) r.st[j] = sc.st[k];
        }
    }
    runs_store(te, &r);
    runs_free(&r);
    runs_free(&sc);
    restyle_done(te, redraw);
}

static void d_eol(struct gcall *c) { R32(c, (uint8_t)A(c, 0) == 0x0D); }

static void d_draw(struct gcall *c) { DG("_DrawText", A(c, 2), (uint32_t)(uint16_t)A(c, 0), (uint32_t)(uint16_t)A(c, 1)); }

static void d_width(struct gcall *c)
{
    R32(c, (uint16_t)DG("_TextWidth", A(c, 2), (uint32_t)(uint16_t)A(c, 1), (uint32_t)(uint16_t)A(c, 0)));
}

static void d_nwidth(struct gcall *c)
{
    R32(c, (uint16_t)DG("_TextWidth", A(c, 4), (uint32_t)(uint16_t)A(c, 1), (uint32_t)(uint16_t)A(c, 0)));
}

static void d_textwidth(struct gcall *c)
{
    uint32_t te = A(c, 4);
    uint32_t nw = te_valid(te) ? dispatch_hook(te, D_NWIDTH) : 0, w = te_valid(te) ? dispatch_hook(te, D_WIDTH) : 0;
    if (nw && nw != def_nwidth) {
        uint32_t ls = gcalloc(1, 2);
        uint32_t args[8] = {(uint32_t)(uint16_t)A(c, 0), (uint32_t)(uint16_t)A(c, 1), 0, 0, A(c, 2), ls, A(c, 3), te};
        R32(c, (uint16_t)cpu_call(nw, args, 8));
        gfree(ls);
        return;
    }
    if (w && w != def_width) {
        uint32_t args[5] = {(uint32_t)(uint16_t)A(c, 0), (uint32_t)(uint16_t)A(c, 1), A(c, 2), A(c, 3), te};
        R32(c, (uint16_t)cpu_call(w, args, 5));
        return;
    }
    d_width(c);
}

static void d_hittest(struct gcall *c)
{
    uint32_t len = (uint16_t)A(c, 0), off = (uint16_t)A(c, 1), buf = A(c, 3);
    uint32_t pw = A(c, 6), co = A(c, 7), pic = A(c, 8);
    int32_t target = pw ? (int16_t)gr16(pw) : 0;
    uint32_t locs = gcalloc(len + 1, 2);
    DG("_MeasureText", len, buf + off, locs);
    int32_t best = 0, dist = INT32_MAX;
    for (uint32_t k = 0; k <= len; ++k) {
        int32_t d = abs((int16_t)gr16(locs + 2 * k) - target);
        if (d < dist) {
            dist = d;
            best = (int32_t)k;
        }
    }
    int32_t total = (int16_t)gr16(locs + 2 * len);
    gfree(locs);
    if (co) gw16(co, (uint16_t)(off + (uint32_t)best));
    if (pic) gw8(pic, 0);
    if (pw) gw16(pw, (uint16_t)(target > total ? target - total : 0));
    R32(c, target <= total);
}

static void d_findword(struct gcall *c)
{
    uint32_t te = A(c, 3);
    int32_t ws = 0, we = 0;
    if (te_valid(te)) default_word(te, (uint16_t)A(c, 0), &ws, &we);
    if (A(c, 4)) gw16(A(c, 4), (uint16_t)ws);
    if (A(c, 5)) gw16(A(c, 5), (uint16_t)we);
}

static void d_recalc(struct gcall *c)
{
    uint32_t te = te_for_ptr(A(c, 0));
    if (A(c, 2)) gw16(A(c, 2), 0);
    if (A(c, 3)) gw16(A(c, 3), 0);
    if (A(c, 4)) gw16(A(c, 4), te ? (uint16_t)tlen(te) : 0);
}

static void d_dotext(struct gcall *c)
{
    uint32_t te = te_for_ptr(A(c, 0));
    int32_t first = (uint16_t)A(c, 1), last = (uint16_t)A(c, 2);
    int16_t selector = (int16_t)A(c, 3);
    if (A(c, 4)) gw32(A(c, 4), te ? RL(te, TE_INPORT) : ctl_current_port());
    if (!te) return;
    uint32_t saved = hook_dotext;
    hook_dotext = 0;
    if (selector == SEL_FIND) {
        int32_t v = (int16_t)gr16(gr32(te) + TE_SELPOINT), h = (int16_t)gr16(gr32(te) + TE_SELPOINT + 2);
        int32_t o = offset_on_line(te, line_of(te, first), h, 0);
        (void)v;
        if (A(c, 5)) gw16(A(c, 5), (uint16_t)o);
    } else if (selector == SEL_DRAW) {
        int n = line_of(te, first);
        int16_t r[4] = {(int16_t)line_top(te, n), -32767, (int16_t)(line_top(te, n) + line_height(te, n)), 32767};
        (void)last;
        draw_lines(te, r);
    } else if (selector == SEL_HILITE) {
        hilite_range(te, first, last, 0);
    } else if (selector == SEL_CARET) {
        int16_t r[4];
        caret_rect(te, r);
        invoke_rect_hook(te, TE_CARETHOOK, r);
    }
    hook_dotext = saved;
}

static void d_clickloop(struct gcall *c)
{
    uint32_t te = te_for_ptr(A(c, 0));
    R32(c, 1);
    if (!te || !feature_on(te, F_AUTOSCROLL)) return;
    struct carbon_input *in = carbon_input_state();
    int32_t h, v;
    global_to_local(RL(te, TE_INPORT), in->h, in->v, &h, &v);
    int16_t view[4];
    rrect(te, TE_VIEW, view);
    int32_t lh = line_height(te, line_of(te, R16(te, TE_SELSTART)));
    int32_t dv = v < view[0] ? lh : v > view[2] ? -lh : 0;
    int32_t dh = h < view[1] ? view[1] - h : h > view[3] ? view[3] - h : 0;
    if (dv || dh) pin_scroll(te, dh, dv);
}

static void d_timer(struct gcall *c)
{
    uint32_t te = A(c, 1);
    if (te_valid(te)) {
        WL(te, TE_CARETTIME, 0);
        blink(te);
    }
}

static void ensure_defaults(void)
{
    if (def_eol) return;
    def_eol = bridge_callback(d_eol, "TextEdit end-of-line hook");
    def_draw = bridge_callback(d_draw, "TextEdit draw hook");
    def_width = bridge_callback(d_width, "TextEdit width hook");
    def_hittest = bridge_callback(d_hittest, "TextEdit hit-test hook");
    def_nwidth = bridge_callback(d_nwidth, "TextEdit new width hook");
    def_textwidth = bridge_callback(d_textwidth, "TextEdit text width hook");
    def_findword = bridge_callback(d_findword, "TextEdit find-word hook");
    def_recalc = bridge_callback(d_recalc, "TextEdit recalc hook");
    def_dotext = bridge_callback(d_dotext, "TextEdit do-text hook");
    def_clickloop = bridge_callback(d_clickloop, "TextEdit click loop");
    def_timer = bridge_callback(d_timer, "TextEdit idle timer");
    hook_dotext = def_dotext;
    hook_recalc = def_recalc;
    hook_findword = def_findword;
    CFCharacterSetRef alnum = CFCharacterSetGetPredefined(kCFCharacterSetAlphaNumeric);
    const UniChar *roman = s32_mac_roman();
    for (int k = 0; k < 256; ++k) word_table[k] = k > 0x20 && roman && CFCharacterSetIsCharacterMember(alnum, roman[k]);
}

static uint32_t te_arg(struct gcall *c, unsigned i)
{
    uint32_t te = A(c, i);
    return te_valid(te) ? te : 0;
}

BRIDGE(b_TENew)
{
    uint32_t port = ctl_current_port();
    if (!ctl_port_valid(port) || !A(c, 0) || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    int16_t d[4], v[4];
    memcpy(d, AP(c, 0), 8);
    memcpy(v, AP(c, 1), 8);
    R32(c, te_new_record(port, d, v, 0));
}

BRIDGE(b_TEStyleNew)
{
    uint32_t port = ctl_current_port();
    if (!ctl_port_valid(port) || !A(c, 0) || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    int16_t d[4], v[4];
    memcpy(d, AP(c, 0), 8);
    memcpy(v, AP(c, 1), 8);
    R32(c, te_new_record(port, d, v, 1));
}

BRIDGE(b_TEDispose)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_dispose(te);
}

BRIDGE(b_TESetText)
{
    uint32_t te = te_arg(c, 2);
    if (!te) return;
    int32_t n = (int32_t)A(c, 1);
    if (n > MAX_TEXT) n = MAX_TEXT;
    if (n < 0 || !A(c, 0)) n = 0;
    uint8_t *tmp = malloc((size_t)(n ? n : 1));
    if (n) memcpy(tmp, AP(c, 0), (size_t)n);
    te_set_text(te, tmp, n);
    free(tmp);
}

BRIDGE(b_TEGetText)
{
    uint32_t te = te_arg(c, 0);
    R32(c, te ? RL(te, TE_HTEXT) : 0);
}

BRIDGE(b_TEIdle)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_idle(te);
}

BRIDGE(b_TESetSelect)
{
    uint32_t te = te_arg(c, 2);
    if (!te) return;
    te_set_select(te, (int32_t)A(c, 0), (int32_t)A(c, 1));
    if (styled(te)) null_clear(te);
    te_sel_view(te);
}

BRIDGE(b_TEActivate)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_activate(te, 1);
}

BRIDGE(b_TEDeactivate)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_activate(te, 0);
}

BRIDGE(b_TEKey)
{
    uint32_t te = te_arg(c, 1);
    if (te) te_key(te, (uint8_t)A(c, 0));
}

BRIDGE(b_TECut)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_cut(te);
}

BRIDGE(b_TECopy)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_copy(te);
}

BRIDGE(b_TEPaste)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_paste(te);
}

BRIDGE(b_TEDelete)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_delete(te);
}

BRIDGE(b_TEInsert)
{
    uint32_t te = te_arg(c, 2);
    if (!te) return;
    int32_t n = (int32_t)A(c, 1);
    if (n <= 0 || !A(c, 0)) return;
    if (tlen(te) + n > MAX_TEXT) n = MAX_TEXT - tlen(te);
    if (n <= 0) return;
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    uint8_t *tmp = malloc((size_t)n);
    memcpy(tmp, AP(c, 0), (size_t)n);
    before_change(te);
    insert_plain(te, a, a, tmp, n, NULL);
    free(tmp);
    null_clear(te);
    set_sel(te, a + n, b + n);
    changed(te, a, n);
}

BRIDGE(b_TESetAlignment)
{
    uint32_t te = te_arg(c, 1);
    if (te) W16(te, TE_JUST, (int16_t)A(c, 0));
}

BRIDGE(b_TEUpdate)
{
    uint32_t te = te_arg(c, 1);
    if (!te || !A(c, 0)) return;
    int16_t r[4];
    memcpy(r, AP(c, 0), 8);
    te_update(te, r);
}

BRIDGE(b_TETextBox)
{
    uint32_t port = ctl_current_port();
    if (!ctl_port_valid(port) || !A(c, 2)) return;
    int16_t box[4];
    memcpy(box, AP(c, 2), 8);
    int32_t n = (int32_t)A(c, 1);
    if (n < 0 || !A(c, 0)) n = 0;
    if (n > MAX_TEXT) n = MAX_TEXT;
    uint32_t te = te_new_record(port, box, box, 0);
    if (!te) return;
    struct te_host *h = host_of(te);
    if (h) h->box = 1;
    uint8_t *tmp = malloc((size_t)(n ? n : 1));
    if (n) memcpy(tmp, AP(c, 0), (size_t)n);
    te_set_text(te, tmp, n);
    free(tmp);
    W16(te, TE_JUST, (int16_t)A(c, 3));
    if (port_drawable(port)) {
        struct clip_save cs;
        clip_push(&cs, port, box, NULL);
        uint32_t g = dg_rect(box);
        DG("_EraseRect", g);
        gfree(g);
        clip_pop(&cs);
        te_update(te, box);
    }
    te_dispose(te);
}

BRIDGE(b_TEScroll)
{
    uint32_t te = te_arg(c, 2);
    if (te) scroll_by(te, (int16_t)A(c, 0), (int16_t)A(c, 1));
}

BRIDGE(b_TEPinScroll)
{
    uint32_t te = te_arg(c, 2);
    if (te) pin_scroll(te, (int16_t)A(c, 0), (int16_t)A(c, 1));
}

BRIDGE(b_TESelView)
{
    uint32_t te = te_arg(c, 0);
    if (te) te_sel_view(te);
}

static int16_t feature_flag(uint32_t te, int16_t feature, int16_t action)
{
    if (feature < 0 || feature > 7) return 0;
    uint32_t d = RL(te, TE_DISPATCH);
    if (!d || !gr32(d)) return 0;
    uint32_t flags = gr32(gr32(d) + D_FLAGS);
    int16_t old = (int16_t)((flags >> feature) & 1);
    if (action == 1) flags |= 1u << feature;
    else if (action == 0) flags &= ~(1u << feature);
    gw32(gr32(d) + D_FLAGS, flags);
    return old;
}

BRIDGE(b_TEAutoView)
{
    uint32_t te = te_arg(c, 1);
    if (te) feature_flag(te, F_AUTOSCROLL, (uint8_t)A(c, 0) ? 1 : 0);
}

BRIDGE(b_TEFeatureFlag)
{
    uint32_t te = te_arg(c, 2);
    R32(c, te ? (uint32_t)(int32_t)feature_flag(te, (int16_t)A(c, 0), (int16_t)A(c, 1)) : 0);
}

BRIDGE(b_TECalText)
{
    uint32_t te = te_arg(c, 0);
    if (!te) return;
    tell_recalc_hook(te, 0, 0);
    recalc(te);
    update_sel_rect(te);
}

BRIDGE(b_TEGetHeight)
{
    uint32_t te = te_arg(c, 2);
    R32(c, te ? (uint32_t)text_height(te, (int32_t)A(c, 1), (int32_t)A(c, 0)) : 0);
}

BRIDGE(b_TEGetOffset)
{
    uint32_t te = te_arg(c, 1);
    int16_t v = (int16_t)(A(c, 0) & 0xFFFF), h = (int16_t)(A(c, 0) >> 16);
    R32(c, te ? (uint32_t)offset_at(te, v, h, 1) : 0);
}

BRIDGE(b_TEGetPoint)
{
    uint32_t te = te_arg(c, 1);
    if (!te) {
        R32(c, 0);
        return;
    }
    int32_t h, v;
    point_of(te, (int16_t)A(c, 0), &h, &v);
    R32(c, dg_point((int16_t)v, (int16_t)h));
}

BRIDGE(b_TEClick)
{
    uint32_t te = te_arg(c, 2);
    if (!te) return;
    te_click(te, (int16_t)(A(c, 0) & 0xFFFF), (int16_t)(A(c, 0) >> 16), (uint8_t)A(c, 1) != 0);
}

BRIDGE(b_TESetStyleHandle)
{
    uint32_t te = te_arg(c, 1);
    if (te && styled(te) && A(c, 0)) WL(te, TE_TXFONT, A(c, 0));
}

BRIDGE(b_TEGetStyleHandle)
{
    uint32_t te = te_arg(c, 0);
    R32(c, te ? style_handle(te) : 0);
}

BRIDGE(b_TEGetStyle)
{
    uint32_t te = te_arg(c, 4);
    if (!te) return;
    struct tstyle s;
    int16_t h, a;
    int32_t o = (int16_t)A(c, 0);
    if (o < 0) o = 0;
    if (o > tlen(te)) o = tlen(te);
    if (styled(te)) {
        style_at(te, o, &s);
        style_metrics(RL(te, TE_INPORT), &s, &h, &a);
    } else {
        mono_style(te, &s);
        h = R16(te, TE_LINEHEIGHT);
        a = R16(te, TE_ASCENT);
    }
    if (A(c, 1)) {
        gw16(A(c, 1), (uint16_t)s.font);
        gw8(A(c, 1) + 2, s.face);
        gw8(A(c, 1) + 3, 0);
        gw16(A(c, 1) + 4, (uint16_t)s.size);
        memcpy(g2h(A(c, 1) + 6), s.rgb, 6);
    }
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)h);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)a);
}

static int32_t desk_flavor(uint32_t type, uint32_t *data)
{
    uint32_t slot = gcalloc(1, 8);
    DG("_GetCurrentScrap", slot);
    uint32_t scrap = gr32(slot);
    int32_t err = (int32_t)DG("_GetScrapFlavorSize", scrap, type, slot + 4);
    *data = 0;
    if (err == noErr) {
        uint32_t n = gr32(slot + 4);
        uint32_t buf = gcalloc(1, n ? n : 1);
        err = (int32_t)DG("_GetScrapFlavorData", scrap, type, slot + 4, buf);
        if (err == noErr) {
            uint32_t h = s32_handle_new(gr32(slot + 4), 1);
            memcpy(g2h(gr32(h)), g2h(buf), gr32(slot + 4));
            *data = h;
        }
        gfree(buf);
    }
    gfree(slot);
    return err;
}

BRIDGE(b_TEStylePaste)
{
    uint32_t te = te_arg(c, 0);
    if (!te) return;
    uint32_t text = 0, st = 0;
    if (desk_flavor('TEXT', &text) != noErr || !text) return;
    if (styled(te)) desk_flavor('styl', &st);
    int32_t n = (int32_t)s32_handle_size(text);
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    if (tlen(te) - (b - a) + n <= MAX_TEXT) {
        uint8_t *tmp = malloc((size_t)(n ? n : 1));
        memcpy(tmp, g2h(gr32(text)), (size_t)n);
        before_change(te);
        if (st && styled(te)) {
            style_insert(te, a, b, tmp, n, st);
        } else {
            struct tstyle s;
            int have = 0;
            if (styled(te)) {
                have = null_get(te, &s);
                if (!have) style_at(te, a < b ? a : (a > 0 ? a - 1 : 0), &s);
            }
            insert_plain(te, a, b, tmp, n, styled(te) ? &s : NULL);
        }
        null_clear(te);
        free(tmp);
        set_sel(te, a + n, a + n);
        changed(te, a, n - (b - a));
    }
    s32_handle_dispose(text);
    if (st) s32_handle_dispose(st);
}

BRIDGE(b_TESetStyle)
{
    uint32_t te = te_arg(c, 3);
    if (!te || !A(c, 1)) return;
    struct tstyle s;
    read_textstyle(A(c, 1), &s);
    set_style(te, (int16_t)A(c, 0), &s, (uint8_t)A(c, 2) != 0);
}

BRIDGE(b_TEReplaceStyle)
{
    uint32_t te = te_arg(c, 4);
    if (!te || !styled(te) || !A(c, 1) || !A(c, 2)) return;
    int16_t mode = (int16_t)A(c, 0);
    struct tstyle olds, news;
    read_textstyle(A(c, 1), &olds);
    read_textstyle(A(c, 2), &news);
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND), len = tlen(te);
    if (a >= b) return;
    struct truns r;
    runs_load(te, &r);
    runs_split(&r, a, len);
    runs_split(&r, b, len);
    for (int k = 0; k < r.n; ++k) {
        if (in_range(r.start[k], a, b) && attr_eq(&r.st[k], &olds, mode)) apply_style(&r.st[k], mode & MODE_ALL, &news, 0, 0);
    }
    runs_store(te, &r);
    runs_free(&r);
    restyle_done(te, (uint8_t)A(c, 3) != 0);
}

BRIDGE(b_TEGetStyleScrapHandle)
{
    uint32_t te = te_arg(c, 0);
    R32(c, te ? style_scrap(te, R16(te, TE_SELSTART), R16(te, TE_SELEND)) : 0);
}

BRIDGE(b_TEStyleInsert)
{
    uint32_t te = te_arg(c, 3);
    if (!te || !A(c, 0)) return;
    int32_t n = (int32_t)A(c, 1);
    if (n <= 0) return;
    if (tlen(te) + n > MAX_TEXT) n = MAX_TEXT - tlen(te);
    if (n <= 0) return;
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    uint8_t *tmp = malloc((size_t)n);
    memcpy(tmp, AP(c, 0), (size_t)n);
    before_change(te);
    if (A(c, 2) && styled(te)) style_insert(te, a, a, tmp, n, A(c, 2));
    else insert_plain(te, a, a, tmp, n, NULL);
    free(tmp);
    null_clear(te);
    set_sel(te, a + n, b + n);
    changed(te, a, n);
}

BRIDGE(b_TEContinuousStyle)
{
    uint32_t te = te_arg(c, 2);
    uint32_t mode_at = A(c, 0), out = A(c, 1);
    if (!te || !mode_at) {
        R32(c, 0);
        return;
    }
    int16_t mode = (int16_t)gr16(mode_at);
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND), len = tlen(te);
    struct tstyle s;
    if (!styled(te) || a >= b) {
        if (!styled(te)) mono_style(te, &s);
        else insertion_style(te, a, &s);
        write_textstyle(out, &s, mode);
        R32(c, 1);
        return;
    }
    struct truns r;
    runs_load(te, &r);
    int first = runs_index(&r, a, len);
    struct tstyle base = r.st[first];
    int font_ok = 1, size_ok = 1, color_ok = 1, face_same = 1;
    uint8_t common = base.face;
    for (int k = first; k < r.n && r.start[k] < b; ++k) {
        if (r.st[k].font != base.font) font_ok = 0;
        if (r.st[k].size != base.size) size_ok = 0;
        if (memcmp(r.st[k].rgb, base.rgb, 6)) color_ok = 0;
        if (r.st[k].face != base.face) face_same = 0;
        common &= r.st[k].face;
    }
    runs_free(&r);
    int16_t kept = 0;
    if ((mode & MODE_FONT) && font_ok) kept |= MODE_FONT;
    if ((mode & MODE_SIZE) && size_ok) kept |= MODE_SIZE;
    if ((mode & MODE_COLOR) && color_ok) kept |= MODE_COLOR;
    if ((mode & MODE_FACE) && (face_same || common)) kept |= MODE_FACE;
    s = base;
    s.face = common;
    write_textstyle(out, &s, kept);
    gw16(mode_at, (uint16_t)kept);
    R32(c, kept == (mode & MODE_ALL));
}

BRIDGE(b_TEUseStyleScrap)
{
    uint32_t te = te_arg(c, 4);
    if (te) use_style_scrap(te, (int32_t)A(c, 0), (int32_t)A(c, 1), A(c, 2), (uint8_t)A(c, 3) != 0);
}

BRIDGE(b_TECustomHook)
{
    uint32_t te = te_arg(c, 2), addr = A(c, 1);
    int16_t which = (int16_t)A(c, 0);
    if (!te || !addr) return;
    if (which == 8 || which == 9) {
        uint32_t v = gr32(addr);
        te_set_tsmte_hooks(te, which == 8 ? &v : NULL, which == 9 ? &v : NULL, which);
        gw32(addr, v);
        return;
    }
    uint32_t off;
    switch (which) {
    case 0: off = D_EOL; break;
    case 1: off = D_DRAW; break;
    case 2: off = D_WIDTH; break;
    case 3: off = D_HITTEST; break;
    case 6: off = D_NWIDTH; break;
    case 7: off = D_TEXTWIDTH; break;
    default: return;
    }
    uint32_t d = RL(te, TE_DISPATCH);
    if (!d || !gr32(d)) return;
    uint32_t old = gr32(gr32(d) + off);
    gw32(gr32(d) + off, gr32(addr));
    gw32(addr, old);
}

BRIDGE(b_TENumStyles)
{
    uint32_t te = te_arg(c, 2);
    if (!te || !styled(te)) {
        R32(c, 1);
        return;
    }
    int32_t a = (int32_t)A(c, 0), b = (int32_t)A(c, 1), len = tlen(te);
    struct truns r;
    runs_load(te, &r);
    int32_t count = 0;
    for (int k = runs_index(&r, a, len); a <= b && k < r.n && (!count || r.start[k] <= b); ++k) ++count;
    runs_free(&r);
    R32(c, (uint32_t)count);
}

BRIDGE(b_TEGetHiliteRgn)
{
    uint32_t te = te_arg(c, 1), rgn = A(c, 0);
    if (!te || !rgn) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct qrgn *out = wm_rgn_new(), *one = wm_rgn_new();
    int32_t a = R16(te, TE_SELSTART), b = R16(te, TE_SELEND);
    if (a < b) {
        int last = hilite_last(te, a, b);
        for (int n = line_of(te, a); n <= last; ++n) {
            int16_t r[4];
            line_rect(te, n, a, b, r);
            wm_rgn_rect(one, r);
            wm_rgn_union(out, one);
        }
    }
    wm_rgn_write(rgn, out);
    wm_rgn_free(out);
    wm_rgn_free(one);
    R32(c, noErr);
}

BRIDGE(b_TEScrapHandle) { R32(c, ensure_scrap()); }

BRIDGE(b_TEGetScrapLength)
{
    ensure_scrap();
    R32(c, (uint32_t)scrap_len);
}

BRIDGE(b_TESetScrapLength)
{
    ensure_scrap();
    scrap_len = (int32_t)A(c, 0);
}

BRIDGE(b_TESetScrapHandle)
{
    ensure_scrap();
    scrap_h = A(c, 0);
}

BRIDGE(b_TEFromScrap)
{
    uint32_t text = 0;
    int32_t err = desk_flavor('TEXT', &text);
    if (err == noErr && text) {
        uint32_t n = s32_handle_size(text);
        uint8_t *tmp = malloc(n ? n : 1);
        memcpy(tmp, g2h(gr32(text)), n);
        scrap_put(tmp, (int32_t)n);
        free(tmp);
        s32_handle_dispose(text);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_TEToScrap)
{
    uint32_t h = ensure_scrap();
    uint32_t slot = gcalloc(1, 4);
    DG("_GetCurrentScrap", slot);
    int32_t n = scrap_len;
    if ((uint32_t)n > s32_handle_size(h)) n = (int32_t)s32_handle_size(h);
    uint32_t data = gmemdup(n > 0 ? g2h(gr32(h)) : "", (size_t)(n > 0 ? n : 1));
    int32_t err = (int32_t)DG("_PutScrapFlavor", gr32(slot), 'TEXT', 0, (uint32_t)(n > 0 ? n : 0), data);
    gfree(data);
    gfree(slot);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TESetClickLoop)
{
    uint32_t te = te_arg(c, 1);
    if (te) WL(te, TE_CLICKLOOP, A(c, 0));
}

BRIDGE(b_TEGetDoTextHook)
{
    ensure_defaults();
    R32(c, hook_dotext);
}

BRIDGE(b_TESetDoTextHook)
{
    ensure_defaults();
    hook_dotext = A(c, 0) ? A(c, 0) : def_dotext;
}

BRIDGE(b_TEGetRecalcHook)
{
    ensure_defaults();
    R32(c, hook_recalc);
}

BRIDGE(b_TESetRecalcHook)
{
    ensure_defaults();
    hook_recalc = A(c, 0) ? A(c, 0) : def_recalc;
}

BRIDGE(b_TEGetFindWordHook)
{
    ensure_defaults();
    R32(c, hook_findword);
}

BRIDGE(b_TESetFindWordHook)
{
    ensure_defaults();
    hook_findword = A(c, 0) ? A(c, 0) : def_findword;
}

BRIDGE(b_LMGetWordRedraw) { R32(c, word_redraw); }
BRIDGE(b_LMSetWordRedraw) { word_redraw = (uint8_t)A(c, 0); }

static void invoke_n(struct gcall *c, unsigned words)
{
    uint64_t result = c->args[words] ? cpu_call(c->args[words], c->args, words) : 0;
    c->eax = (uint32_t)result;
    c->edx = (uint32_t)(result >> 32);
}

BRIDGE(b_invoke8) { invoke_n(c, 8); }
BRIDGE(b_invoke9) { invoke_n(c, 9); }

struct etxt_entry {
    uint32_t control;
    uint32_t te;
    int16_t frame[4];
    struct etxt_entry *next;
};
static struct etxt_entry *etxts;

static struct etxt_entry *etxt_find(uint32_t control)
{
    for (struct etxt_entry *e = etxts; e; e = e->next) {
        if (e->control == control) return e;
    }
    return NULL;
}

static void etxt_rects(struct hiobject *v, int16_t out[4])
{
    struct cview *cv = ctl_view(v);
    int16_t q[4];
    ctl_rect_to_qd(cv->frame, q);
    out[0] = (int16_t)(q[0] + 2);
    out[1] = (int16_t)(q[1] + 3);
    out[2] = (int16_t)(q[2] - 2);
    out[3] = (int16_t)(q[3] - 3);
    if (out[3] < out[1]) out[3] = out[1];
    if (out[2] < out[0]) out[2] = out[0];
}

static uint32_t etxt_te(struct hiobject *v)
{
    struct etxt_entry *e = etxt_find(v->ref);
    if (!e) {
        struct cview *cv = ctl_view(v);
        struct cwindow *w = cv ? carbon_window(cv->window) : NULL;
        uint32_t port = w ? w->port : ctl_current_port();
        int16_t r[4];
        etxt_rects(v, r);
        uint32_t te = te_new_record(ctl_port_valid(port) ? port : 0, r, r, 0);
        if (!te) return 0;
        te_set_font(te, 0, 0, 12);
        e = calloc(1, sizeof(*e));
        e->control = v->ref;
        e->te = te;
        memcpy(e->frame, r, 8);
        e->next = etxts;
        etxts = e;
        struct te_host *h = host_of(te);
        if (h) h->control = v->ref;
        return te;
    }
    if (!te_valid(e->te)) return 0;
    int16_t r[4];
    etxt_rects(v, r);
    if (memcmp(r, e->frame, 8)) {
        int16_t dest[4];
        rrect(e->te, TE_DEST, dest);
        int16_t dv = (int16_t)(r[0] - e->frame[0]), dh = (int16_t)(r[1] - e->frame[1]);
        int16_t nd[4] = {(int16_t)(dest[0] + dv), (int16_t)(dest[1] + dh), (int16_t)(dest[0] + dv + (r[2] - r[0])),
                         (int16_t)(dest[1] + dh + (r[3] - r[1]))};
        memcpy(e->frame, r, 8);
        te_set_rects(e->te, nd, r);
    }
    return e->te;
}

uint32_t te_control_handle(uint32_t control)
{
    struct hiobject *v = ctl_live(control);
    return v ? etxt_te(v) : 0;
}

static CFStringRef etxt_copy(struct hiobject *v)
{
    uint32_t te = etxt_te(v);
    if (!te) return CFStringCreateCopy(NULL, CFSTR(""));
    CFStringRef s = CFStringCreateWithBytes(NULL, g2h(tptr(te)), tlen(te), kCFStringEncodingMacRoman, false);
    return s ? s : CFStringCreateCopy(NULL, CFSTR(""));
}

static void etxt_set(struct hiobject *v, CFStringRef text)
{
    uint32_t te = etxt_te(v);
    if (!te) return;
    CFIndex length = text ? CFStringGetLength(text) : 0, used = 0;
    if (text) CFStringGetBytes(text, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, NULL, 0, &used);
    uint8_t *bytes = malloc((size_t)used + 1);
    if (text) CFStringGetBytes(text, CFRangeMake(0, length), kCFStringEncodingMacRoman, '?', false, bytes, used, &used);
    te_set_text(te, bytes, (int32_t)used);
    free(bytes);
}

static void etxt_get_sel(struct hiobject *v, int32_t *start, int32_t *end)
{
    uint32_t te = etxt_te(v);
    *start = te ? R16(te, TE_SELSTART) : 0;
    *end = te ? R16(te, TE_SELEND) : 0;
}

static void etxt_set_sel(struct hiobject *v, int32_t start, int32_t end)
{
    uint32_t te = etxt_te(v);
    if (te) te_set_select(te, start, end);
}

static uint32_t etxt_handle(struct hiobject *v) { return etxt_te(v); }

static void etxt_created(struct hiobject *v) { etxt_te(v); }

static void etxt_disposed(struct hiobject *v)
{
    for (struct etxt_entry **link = &etxts; *link; link = &(*link)->next) {
        if ((*link)->control == v->ref) {
            struct etxt_entry *e = *link;
            *link = e->next;
            if (te_valid(e->te)) te_dispose(e->te);
            free(e);
            return;
        }
    }
}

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
void ctl_set_etxt_backend(const struct ctl_etxt_backend *backend);

static int (*classic_keys_fn)(struct hiobject *v);

void te_set_classic_keys(int (*fn)(struct hiobject *v)) { classic_keys_fn = fn; }

static int etxt_classic_keys(struct hiobject *v) { return classic_keys_fn ? classic_keys_fn(v) : 0; }

static int etxt_active(struct hiobject *v, int *caret)
{
    struct etxt_entry *e = etxt_find(v->ref);
    struct te_host *h = e && te_valid(e->te) ? host_of(e->te) : NULL;
    if (!h || !R16(e->te, TE_ACTIVE)) return 0;
    *caret = h->shown;
    return 1;
}

static const struct ctl_etxt_backend etxt_backend = {
    etxt_copy, etxt_set, etxt_get_sel, etxt_set_sel, etxt_handle, etxt_created, etxt_disposed, etxt_classic_keys, etxt_active,
};

static const struct bridge_def defs[] = {
    BFN("_TENew", b_TENew),
    BFN("_TEStyleNew", b_TEStyleNew),
    BFN("_TEDispose", b_TEDispose),
    BFN("_TESetText", b_TESetText),
    BFN("_TEGetText", b_TEGetText),
    BFN("_TEIdle", b_TEIdle),
    BFN("_TESetSelect", b_TESetSelect),
    BFN("_TEActivate", b_TEActivate),
    BFN("_TEDeactivate", b_TEDeactivate),
    BFN("_TEKey", b_TEKey),
    BFN("_TECut", b_TECut),
    BFN("_TECopy", b_TECopy),
    BFN("_TEPaste", b_TEPaste),
    BFN("_TEDelete", b_TEDelete),
    BFN("_TEInsert", b_TEInsert),
    BFN("_TESetAlignment", b_TESetAlignment),
    BFN("_TEUpdate", b_TEUpdate),
    BFN("_TETextBox", b_TETextBox),
    BFN("_TEScroll", b_TEScroll),
    BFN("_TESelView", b_TESelView),
    BFN("_TEPinScroll", b_TEPinScroll),
    BFN("_TEAutoView", b_TEAutoView),
    BFN("_TECalText", b_TECalText),
    BFN("_TEGetOffset", b_TEGetOffset),
    BFN("_TEGetPoint", b_TEGetPoint),
    BFN("_TEClick", b_TEClick),
    BFN("_TESetStyleHandle", b_TESetStyleHandle),
    BFN("_TEGetStyleHandle", b_TEGetStyleHandle),
    BFN("_TEGetStyle", b_TEGetStyle),
    BFN("_TEStylePaste", b_TEStylePaste),
    BFN("_TESetStyle", b_TESetStyle),
    BFN("_TEReplaceStyle", b_TEReplaceStyle),
    BFN("_TEGetStyleScrapHandle", b_TEGetStyleScrapHandle),
    BFN("_TEStyleInsert", b_TEStyleInsert),
    BFN("_TEGetHeight", b_TEGetHeight),
    BFN("_TEContinuousStyle", b_TEContinuousStyle),
    BFN("_TEUseStyleScrap", b_TEUseStyleScrap),
    BFN("_TECustomHook", b_TECustomHook),
    BFN("_TENumStyles", b_TENumStyles),
    BFN("_TEFeatureFlag", b_TEFeatureFlag),
    BFN("_TEGetHiliteRgn", b_TEGetHiliteRgn),
    BFN("_TESetScrapLength", b_TESetScrapLength),
    BFN("_TEFromScrap", b_TEFromScrap),
    BFN("_TEToScrap", b_TEToScrap),
    BFN("_TESetClickLoop", b_TESetClickLoop),
    BFN("_TEGetDoTextHook", b_TEGetDoTextHook),
    BFN("_TESetDoTextHook", b_TESetDoTextHook),
    BFN("_TEGetRecalcHook", b_TEGetRecalcHook),
    BFN("_TESetRecalcHook", b_TESetRecalcHook),
    BFN("_TEGetFindWordHook", b_TEGetFindWordHook),
    BFN("_TESetFindWordHook", b_TESetFindWordHook),
    BFN("_TEScrapHandle", b_TEScrapHandle),
    BFN("_TEGetScrapHandle", b_TEScrapHandle),
    BFN("_TESetScrapHandle", b_TESetScrapHandle),
    BFN("_TEGetScrapLength", b_TEGetScrapLength),
    BFN("_LMGetWordRedraw", b_LMGetWordRedraw),
    BFN("_LMSetWordRedraw", b_LMSetWordRedraw),
    BFN("_NewHighHookUPP", bridge_upp_new),
    BFN("_NewEOLHookUPP", bridge_upp_new),
    BFN("_NewCaretHookUPP", bridge_upp_new),
    BFN("_NewWidthHookUPP", bridge_upp_new),
    BFN("_NewTextWidthHookUPP", bridge_upp_new),
    BFN("_NewNWidthHookUPP", bridge_upp_new),
    BFN("_NewDrawHookUPP", bridge_upp_new),
    BFN("_NewHitTestHookUPP", bridge_upp_new),
    BFN("_NewTEFindWordUPP", bridge_upp_new),
    BFN("_NewTERecalcUPP", bridge_upp_new),
    BFN("_NewTEDoTextUPP", bridge_upp_new),
    BFN("_NewTEClickLoopUPP", bridge_upp_new),
    BFN("_DisposeHighHookUPP", bridge_upp_dispose),
    BFN("_DisposeEOLHookUPP", bridge_upp_dispose),
    BFN("_DisposeCaretHookUPP", bridge_upp_dispose),
    BFN("_DisposeWidthHookUPP", bridge_upp_dispose),
    BFN("_DisposeTextWidthHookUPP", bridge_upp_dispose),
    BFN("_DisposeNWidthHookUPP", bridge_upp_dispose),
    BFN("_DisposeDrawHookUPP", bridge_upp_dispose),
    BFN("_DisposeHitTestHookUPP", bridge_upp_dispose),
    BFN("_DisposeTEFindWordUPP", bridge_upp_dispose),
    BFN("_DisposeTERecalcUPP", bridge_upp_dispose),
    BFN("_DisposeTEDoTextUPP", bridge_upp_dispose),
    BFN("_DisposeTEClickLoopUPP", bridge_upp_dispose),
    BFN("_InvokeHighHookUPP", bridge_upp_invoke2),
    BFN("_InvokeEOLHookUPP", bridge_upp_invoke3),
    BFN("_InvokeCaretHookUPP", bridge_upp_invoke2),
    BFN("_InvokeWidthHookUPP", bridge_upp_invoke5),
    BFN("_InvokeTextWidthHookUPP", bridge_upp_invoke5),
    BFN("_InvokeNWidthHookUPP", b_invoke8),
    BFN("_InvokeDrawHookUPP", bridge_upp_invoke5),
    BFN("_InvokeHitTestHookUPP", b_invoke9),
    BFN("_InvokeTEFindWordUPP", bridge_upp_invoke6),
    BFN("_InvokeTERecalcUPP", bridge_upp_invoke5),
    BFN("_InvokeTEDoTextUPP", bridge_upp_invoke6),
    BFN("_InvokeTEClickLoopUPP", bridge_upp_invoke1),
};

void bridge_carbon_textedit_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    ctl_set_etxt_backend(&etxt_backend);
}
