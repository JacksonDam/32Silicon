#include "objc_internal.h"
#include "../interp/interp.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_LEAVES = 64 };

struct leaf {
    char code;
    uint32_t offset;
    uint32_t size;
};

struct layout {
    uint32_t size;
    uint32_t align;
    unsigned count;
    int overflow;
    struct leaf leaves[MAX_LEAVES];
};

const char *otype_skip_qualifiers(const char *t)
{
    for (;; ++t) {
        switch (*t) {
        case 'r': case 'n': case 'N': case 'o': case 'O': case 'R': case 'V': case 'A': continue;
        default: return t;
        }
    }
}

static const char *skip_quoted(const char *t)
{
    if (*t != '"') return t;
    ++t;
    while (*t && *t != '"') ++t;
    return *t ? t + 1 : t;
}

static const char *skip_offset(const char *t)
{
    if (*t == '+' || *t == '-') ++t;
    while (isdigit((unsigned char)*t)) ++t;
    return t;
}

/* the types a block takes, which newer compilers write behind it: @?<v@?@> */
static const char *skip_block_types(const char *t)
{
    if (*t != '<') return t;
    int depth = 0;
    do {
        if (*t == '<') ++depth;
        else if (*t == '>') --depth;
        ++t;
    } while (*t && depth > 0);
    return t;
}

const char *otype_next(const char *t)
{
    t = otype_skip_qualifiers(t);
    switch (*t) {
    case '\0':
        return t;
    case '^':
        return otype_next(t + 1);
    case '@':
        ++t;
        if (*t == '?') return skip_block_types(t + 1);
        if (*t == '"') return skip_quoted(t);
        return t;
    case '[':
        ++t;
        while (isdigit((unsigned char)*t)) ++t;
        t = otype_next(t);
        return *t == ']' ? t + 1 : t;
    case '{':
    case '(': {
        int depth = 0;
        do {
            if (*t == '"') {
                t = skip_quoted(t);
                continue;
            }
            if (*t == '{' || *t == '(') ++depth;
            else if (*t == '}' || *t == ')') --depth;
            ++t;
        } while (*t && depth > 0);
        return t;
    }
    case 'b':
        ++t;
        while (isdigit((unsigned char)*t)) ++t;
        return t;
    default:
        return t + 1;
    }
}

size_t otype_copy(const char *type, char *out, size_t size)
{
    const char *end = otype_next(type);
    size_t length = (size_t)(end - type);
    if (length >= size) length = size - 1;
    memcpy(out, type, length);
    out[length] = '\0';
    return length;
}

int otype_method_args(const char *types, const char **out, int max)
{
    int count = 0;
    const char *t = types;
    while (t && *t && count < max) {
        out[count++] = t;
        t = otype_next(t);
        t = skip_offset(t);
    }
    return count;
}

static int scalar(char c, int guest, uint32_t *size, uint32_t *align)
{
    switch (c) {
    case 'c': case 'C': case 'B':
        *size = *align = 1;
        return 1;
    case 's': case 'S':
        *size = *align = 2;
        return 1;
    case 'i': case 'I': case 'l': case 'L': case 'f': case 'b':
        *size = *align = 4;
        return 1;
    case 'q': case 'Q': case 'd':
        *size = 8;
        *align = guest ? 4 : 8;
        return 1;
    case 'D':
        if (guest) {
            *size = 16;
            *align = 16;
        } else {
            *size = *align = (uint32_t)sizeof(long double);
        }
        return 1;
    case '@': case '#': case ':': case '*': case '^': case '?':
        *size = *align = guest ? 4 : 8;
        return 1;
    case 'v':
        *size = 0;
        *align = 1;
        return 1;
    default:
        return 0;
    }
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
    return a > 1 ? (v + a - 1) & ~(a - 1) : v;
}

static void add_leaf(struct layout *l, char code, uint32_t offset, uint32_t size)
{
    if (!l) return;
    if (l->count >= MAX_LEAVES) {
        l->overflow = 1;
        return;
    }
    l->leaves[l->count].code = code;
    l->leaves[l->count].offset = offset;
    l->leaves[l->count].size = size;
    ++l->count;
}

static const char *lay(const char *t, int guest, uint32_t base, struct layout *l, uint32_t *size_out,
                       uint32_t *align_out)
{
    t = otype_skip_qualifiers(t);
    uint32_t size = 0, align = 1;
    char c = *t;
    if (c == '{' || c == '(') {
        char close = c == '{' ? '}' : ')';
        ++t;
        while (*t && *t != '=' && *t != close) ++t;
        uint32_t offset = 0, bits = 0;
        if (*t == '=') {
            ++t;
            while (*t && *t != close) {
                if (*t == '"') {
                    t = skip_quoted(t);
                    continue;
                }
                uint32_t fsize, falign;
                if (c == '{' && *t == 'b') {
                    uint32_t width = (uint32_t)strtoul(t + 1, NULL, 10);
                    if (bits && bits + width <= 32) {
                        bits += width;
                        t = otype_next(t);
                        continue;
                    }
                    bits = width;
                } else {
                    bits = 0;
                }
                if (c == '{') {
                    uint32_t probe_size, probe_align;
                    lay(t, guest, 0, NULL, &probe_size, &probe_align);
                    offset = align_up(offset, probe_align);
                    t = lay(t, guest, base + offset, l, &fsize, &falign);
                    offset += fsize;
                } else {
                    t = lay(t, guest, base, NULL, &fsize, &falign);
                    if (fsize > offset) offset = fsize;
                }
                if (falign > align) align = falign;
            }
            if (c == '(') add_leaf(l, 'U', base, offset);
        }
        if (*t == close) ++t;
        size = align_up(offset, align);
    } else if (c == '[') {
        ++t;
        uint32_t n = 0;
        while (isdigit((unsigned char)*t)) n = n * 10 + (uint32_t)(*t++ - '0');
        uint32_t esize = 0, ealign = 1;
        const char *element = t;
        t = lay(element, guest, 0, NULL, &esize, &ealign);
        for (uint32_t k = 0; k < n && l && !l->overflow; ++k) lay(element, guest, base + k * esize, l, &esize, &ealign);
        if (*t == ']') ++t;
        size = esize * n;
        align = ealign;
    } else if (c == 'b') {
        t = otype_next(t);
        size = align = 4;
        add_leaf(l, 'I', base, 4);
    } else if (scalar(c, guest, &size, &align)) {
        const char *next = otype_next(t);
        if (c != 'v') add_leaf(l, c, base, size);
        t = next;
    } else {
        t = *t ? t + 1 : t;
    }
    if (size_out) *size_out = size;
    if (align_out) *align_out = align;
    return t;
}

static void compute(const char *type, int guest, struct layout *l)
{
    memset(l, 0, sizeof(*l));
    lay(type, guest, 0, l, &l->size, &l->align);
}

uint32_t otype_size(const char *type, int guest, uint32_t *align)
{
    uint32_t size = 0, a = 1;
    lay(type, guest, 0, NULL, &size, &a);
    if (align) *align = a;
    return size;
}

int otype_is_struct(const char *type)
{
    type = otype_skip_qualifiers(type);
    return *type == '{' || *type == '(' || *type == '[';
}

int otype_integer_class(const char *type)
{
    type = otype_skip_qualifiers(type);
    return *type && strchr("cCBsSiIlLqQ@#:*^?", *type) != NULL;
}

int otype_float_class(const char *type)
{
    type = otype_skip_qualifiers(type);
    return *type == 'f' || *type == 'd' || *type == 'D';
}

int otype_pair_differs(const char *htype, const char *gtype)
{
    struct layout *hp = malloc(sizeof(*hp)), *gp_ = malloc(sizeof(*gp_));
    compute(htype, 0, hp);
    compute(gtype, 1, gp_);
    int differ = hp->size != gp_->size || hp->count != gp_->count || hp->overflow;
    for (unsigned k = 0; !differ && k < hp->count; ++k) {
        char code = hp->leaves[k].code;
        if (hp->leaves[k].offset != gp_->leaves[k].offset || code != gp_->leaves[k].code ||
            strchr("@#:*^?U", code))
            differ = 1;
    }
    free(hp);
    free(gp_);
    return differ;
}

/* "CGPoint" and "_NSPoint" are one structure */
static const char *struct_name(const char *type, size_t *length)
{
    const char *name = otype_skip_qualifiers(type);
    if (*name == '{') ++name;
    if (!strncmp(name, "_NS", 3)) name += 3;
    else if (!strncmp(name, "CG", 2)) name += 2;
    *length = strcspn(name, "=}");
    return name;
}

static int leaf_class(char code)
{
    switch (code) {
    case 'c': case 'C': case 'B': return 'c';
    case 's': case 'S': return 's';
    case 'i': case 'l': return 'i';
    case 'I': case 'L': return 'I';
    default: return code;
    }
}

/* whether a 64-bit method's structure is the one a program's method has: either the same members a 64-bit compiler would
   give it, or a structure of the same name whose members only got wider, as CGFloat and NSInteger did */
int otype_structs_match(const char *host, const char *guest)
{
    char wide[1024];
    otype_host_from_guest(guest, wide, sizeof(wide));
    size_t hlength, glength;
    const char *hname = struct_name(host, &hlength), *gname = struct_name(wide, &glength);
    int named = hlength == glength && !memcmp(hname, gname, hlength) && *hname != '?';
    struct layout *hl = malloc(sizeof(*hl)), *wl = malloc(sizeof(*wl));
    compute(host, 0, hl);
    compute(wide, 0, wl);
    int match = hl->count == wl->count && !hl->overflow && !wl->overflow;
    for (unsigned k = 0; match && k < hl->count; ++k) {
        int h = leaf_class(hl->leaves[k].code), w = leaf_class(wl->leaves[k].code);
        match = (h == w && hl->leaves[k].offset == wl->leaves[k].offset) ||
                (named && ((h == 'd' && w == 'f') || (h == 'q' && w == 'i') || (h == 'Q' && w == 'I')));
    }
    free(hl);
    free(wl);
    return match;
}

static int is_int_code(char c)
{
    switch (c) {
    case 'c': case 'C': case 'B': case 's': case 'S': case 'i': case 'I': case 'l': case 'L': case 'q': case 'Q':
        return 1;
    default:
        return 0;
    }
}

static int is_float_code(char c)
{
    return c == 'f' || c == 'd' || c == 'D';
}

static int64_t read_int(char c, const void *p)
{
    switch (c) {
    case 'c': return *(const int8_t *)p;
    case 'C': case 'B': return *(const uint8_t *)p;
    case 's': { int16_t v; memcpy(&v, p, 2); return v; }
    case 'S': { uint16_t v; memcpy(&v, p, 2); return v; }
    case 'i': case 'l': { int32_t v; memcpy(&v, p, 4); return v; }
    case 'I': case 'L': { uint32_t v; memcpy(&v, p, 4); return v; }
    default: { int64_t v; memcpy(&v, p, 8); return v; }
    }
}

static void write_int(char c, void *p, int64_t v)
{
    switch (c) {
    case 'c': case 'C': case 'B': *(uint8_t *)p = (uint8_t)v; break;
    case 's': case 'S': { uint16_t x = (uint16_t)v; memcpy(p, &x, 2); break; }
    case 'i': case 'l': case 'I': case 'L': { uint32_t x = (uint32_t)v; memcpy(p, &x, 4); break; }
    default: memcpy(p, &v, 8); break;
    }
}

static double read_float(char c, const void *p, int guest)
{
    if (c == 'f') {
        float v;
        memcpy(&v, p, 4);
        return v;
    }
    if (c == 'D') {
        if (guest) return f80_to_double(p);
        long double v;
        memcpy(&v, p, sizeof(v));
        return (double)v;
    }
    double v;
    memcpy(&v, p, 8);
    return v;
}

static void write_float(char c, void *p, double v, int guest)
{
    if (c == 'f') {
        float x = (float)v;
        memcpy(p, &x, 4);
    } else if (c == 'D') {
        if (guest) {
            memset(p, 0, 16);
            double_to_f80(v, p);
        } else {
            long double x = v;
            memcpy(p, &x, sizeof(x));
        }
    } else {
        memcpy(p, &v, 8);
    }
}

static int narrow_word(char hc, char gc)
{
    return (hc == 'q' || hc == 'Q') && (gc == 'i' || gc == 'I' || gc == 'l' || gc == 'L');
}

static int64_t narrow_sentinel(char hc, char gc, int64_t v)
{
    return narrow_word(hc, gc) && v == INT64_MAX ? INT32_MAX : v;
}

static int64_t widen_sentinel(char gc, char hc, int64_t v)
{
    if (!narrow_word(hc, gc)) return v;
    uint32_t word = (uint32_t)v;
    if (word == INT32_MAX) return INT64_MAX;
    if (word == UINT32_MAX) return -1;
    return v;
}

static void leaf_h2g(char hc, const uint8_t *h, char gc, uint8_t *g, uint32_t gsize)
{
    if (is_int_code(hc) || is_float_code(hc)) {
        if (is_float_code(gc)) write_float(gc, g, is_float_code(hc) ? read_float(hc, h, 0) : (double)read_int(hc, h), 1);
        else if (is_int_code(gc))
            write_int(gc, g, is_float_code(hc) ? (int64_t)read_float(hc, h, 0) : narrow_sentinel(hc, gc, read_int(hc, h)));
        else memset(g, 0, gsize);
        return;
    }
    uint64_t raw;
    memcpy(&raw, h, 8);
    uint32_t v = 0;
    switch (hc) {
    case '@':
        /* a contextInfo went out as a plain pointer and comes back to a method that declares it as the block or object it is */
        if (h_in_guest((const void *)(uintptr_t)raw) && objc_guest_owns(h2g((const void *)(uintptr_t)raw)))
            v = h2g((const void *)(uintptr_t)raw);
        else v = objc_to_guest((id)(uintptr_t)raw);
        break;
    case '#':
        if (h_in_guest((const void *)(uintptr_t)raw) && objc_class_host(h2g((const void *)(uintptr_t)raw)))
            v = h2g((const void *)(uintptr_t)raw);
        else v = objc_class_guest((Class)(uintptr_t)raw);
        break;
    case ':': v = sel_guest((SEL)(uintptr_t)raw); break;
    case '*':
        if (!raw) v = 0;
        else if (h_in_guest((const void *)(uintptr_t)raw)) v = h2g((const void *)(uintptr_t)raw);
        else v = objc_guest_cstring((const char *)(uintptr_t)raw);
        break;
    default:
        if (!raw) v = 0;
        else if (h_in_guest((const void *)(uintptr_t)raw)) v = h2g((const void *)(uintptr_t)raw);
        else v = handle_for_opaque((const void *)(uintptr_t)raw);
        break;
    }
    if (gsize >= 4) memcpy(g, &v, 4);
}

static void leaf_g2h(char gc, const uint8_t *g, char hc, uint8_t *h, uint32_t hsize)
{
    if (is_int_code(hc) || is_float_code(hc)) {
        if (is_float_code(hc)) write_float(hc, h, is_float_code(gc) ? read_float(gc, g, 1) : (double)read_int(gc, g), 0);
        else if (is_float_code(gc)) write_int(hc, h, (int64_t)read_float(gc, g, 1));
        else write_int(hc, h, widen_sentinel(gc, hc, read_int(is_int_code(gc) ? gc : 'I', g)));
        return;
    }
    uint32_t v;
    memcpy(&v, g, 4);
    uint64_t raw = 0;
    switch (hc) {
    case '@': raw = (uintptr_t)objc_from_guest(v); break;
    case '#': raw = (uintptr_t)objc_class_host(v); break;
    case ':': raw = (uintptr_t)sel_host(v); break;
    case '*': raw = (uintptr_t)gp(v); break;
    default: raw = handle_is(v) ? (uintptr_t)handle_host(v) : (uintptr_t)gp(v); break;
    }
    if (hsize >= 8) memcpy(h, &raw, 8);
}

static int single_leaf(const char *type, int guest, char *code, uint32_t *size)
{
    const char *t = otype_skip_qualifiers(type);
    char c = *t;
    uint32_t align;
    if (c == 'v' || c == 'b' || !scalar(c, guest, size, &align)) return 0;
    *code = c;
    return 1;
}

int otype_single_leaf(const char *type, int guest, char *code, uint32_t *size)
{
    return single_leaf(type, guest, code, size);
}

void otype_leaf_h2g(char hc, const void *host, char gc, void *guest, uint32_t gsize)
{
    memset(guest, 0, gsize);
    leaf_h2g(hc, host, gc, guest, gsize);
}

void otype_leaf_g2h(char gc, const void *guest, char hc, void *host, uint32_t hsize)
{
    memset(host, 0, hsize);
    leaf_g2h(gc, guest, hc, host, hsize);
}

void otype_h2g(const char *htype, const void *host, const char *gtype, void *guest)
{
    char hc, gc;
    uint32_t hsize, gsize;
    if (single_leaf(htype, 0, &hc, &hsize) && single_leaf(gtype, 1, &gc, &gsize)) {
        memset(guest, 0, gsize);
        leaf_h2g(hc, host, gc, guest, gsize);
        return;
    }
    struct layout *hl = malloc(sizeof(*hl)), *gl = malloc(sizeof(*gl));
    compute(htype, 0, hl);
    compute(gtype, 1, gl);
    memset(guest, 0, gl->size);
    if (hl->overflow || gl->overflow || hl->count != gl->count) {
        memcpy(guest, host, hl->size < gl->size ? hl->size : gl->size);
    } else {
        for (unsigned k = 0; k < hl->count; ++k) {
            const struct leaf *a = &hl->leaves[k], *b = &gl->leaves[k];
            if (a->code == 'U' || b->code == 'U') {
                memcpy((uint8_t *)guest + b->offset, (const uint8_t *)host + a->offset,
                       a->size < b->size ? a->size : b->size);
                continue;
            }
            leaf_h2g(a->code, (const uint8_t *)host + a->offset, b->code, (uint8_t *)guest + b->offset, b->size);
        }
    }
    free(hl);
    free(gl);
}

void otype_g2h(const char *gtype, const void *guest, const char *htype, void *host)
{
    char hc, gc;
    uint32_t hsize, gsize;
    if (single_leaf(htype, 0, &hc, &hsize) && single_leaf(gtype, 1, &gc, &gsize)) {
        memset(host, 0, hsize);
        leaf_g2h(gc, guest, hc, host, hsize);
        return;
    }
    struct layout *hl = malloc(sizeof(*hl)), *gl = malloc(sizeof(*gl));
    compute(htype, 0, hl);
    compute(gtype, 1, gl);
    memset(host, 0, hl->size);
    if (hl->overflow || gl->overflow || hl->count != gl->count) {
        memcpy(host, guest, hl->size < gl->size ? hl->size : gl->size);
    } else {
        for (unsigned k = 0; k < hl->count; ++k) {
            const struct leaf *a = &hl->leaves[k], *b = &gl->leaves[k];
            if (a->code == 'U' || b->code == 'U') {
                memcpy((uint8_t *)host + a->offset, (const uint8_t *)guest + b->offset,
                       a->size < b->size ? a->size : b->size);
                continue;
            }
            leaf_g2h(b->code, (const uint8_t *)guest + b->offset, a->code, (uint8_t *)host + a->offset, a->size);
        }
    }
    free(hl);
    free(gl);
}

struct out {
    char *p;
    size_t left;
};

static void put(struct out *o, char c)
{
    if (o->left > 1) {
        *o->p++ = c;
        --o->left;
    }
}

static const char *copy_quoted(const char *t, struct out *o)
{
    const char *end = skip_quoted(t);
    while (t < end) put(o, *t++);
    return t;
}

static const char *fixed_width_struct(const char *t)
{
    static const char *const shapes[] = {"{?=qiIq}", "{CMTime=qiIq}"};
    for (size_t k = 0; k < sizeof(shapes) / sizeof(shapes[0]); ++k) {
        size_t n = strlen(shapes[k]);
        if (!strncmp(t, shapes[k], n)) return t + n;
    }
    return NULL;
}

static const char *synth(const char *t, int top, int wide, int dbl, struct out *o)
{
    while (*t && strchr("rnNoORVA", *t)) put(o, *t++);
    char c = *t;
    switch (c) {
    case '\0':
        return t;
    case 'q': case 'Q':
        put(o, top && wide ? c : c == 'q' ? 'i' : 'I');
        return t + 1;
    case 'd':
        put(o, top && dbl ? 'd' : 'f');
        return t + 1;
    case '^':
        put(o, '^');
        return synth(t + 1, top, wide, dbl, o);
    case '@':
        put(o, *t++);
        if (*t == '?') {
            put(o, *t++);
            t = skip_block_types(t);
        } else if (*t == '"') {
            t = copy_quoted(t, o);
        }
        return t;
    case '[':
        put(o, *t++);
        while (isdigit((unsigned char)*t)) put(o, *t++);
        t = synth(t, 0, wide, dbl, o);
        if (*t == ']') put(o, *t++);
        return t;
    case '{': case '(': {
        const char *end = c == '{' ? fixed_width_struct(t) : NULL;
        if (end) {
            while (t < end) put(o, *t++);
            return t;
        }
        char close = c == '{' ? '}' : ')';
        put(o, *t++);
        while (*t && *t != '=' && *t != close) put(o, *t++);
        if (*t == '=') {
            put(o, *t++);
            while (*t && *t != close) {
                if (*t == '"') t = copy_quoted(t, o);
                else t = synth(t, 0, wide, dbl, o);
            }
        }
        if (*t == close) put(o, *t++);
        return t;
    }
    case 'b':
        put(o, *t++);
        while (isdigit((unsigned char)*t)) put(o, *t++);
        return t;
    default:
        put(o, c);
        return t + 1;
    }
}

void otype_synthesize_guest(const char *host, int wide64, int real_double, char *out, size_t size)
{
    if (wide64 == OTYPE_EXACT) {
        snprintf(out, size, "%s", host);
        return;
    }
    struct out o = {out, size};
    synth(host, 1, wide64, real_double, &o);
    *o.p = '\0';
}

static int geometry_struct(const char *name, size_t length)
{
    static const char *names[] = {"_NSRect", "_NSPoint", "_NSSize", "CGRect", "CGPoint", "CGSize",
                                  "CGAffineTransform", "_NSRange", "CGVector", "NSEdgeInsets"};
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k) {
        if (strlen(names[k]) == length && !memcmp(names[k], name, length)) return 1;
    }
    return 0;
}

static const char *widen(const char *t, int geometry, struct out *o)
{
    while (*t && strchr("rnNoORVA", *t)) put(o, *t++);
    char c = *t;
    switch (c) {
    case '\0':
        return t;
    case 'f':
        put(o, geometry ? 'd' : 'f');
        return t + 1;
    case 'I': case 'L':
        put(o, geometry ? 'Q' : c);
        return t + 1;
    case 'i': case 'l':
        put(o, geometry ? 'q' : c);
        return t + 1;
    case '^':
        put(o, *t++);
        if (*t == '{' && otype_next(t) - t > 256) {
            /* C++ classes run to thousands of characters; what a pointer leads to is only of use where it is short */
            const char *end = otype_next(t), *name = t;
            while (t < end && *t != '=') ++t;
            if (t - name < 256) {
                while (name < t) put(o, *name++);
                put(o, '}');
            } else {
                put(o, 'v');
            }
            return end;
        }
        return widen(t, 0, o);
    case '@':
        put(o, *t++);
        if (*t == '?') {
            put(o, *t++);
            t = skip_block_types(t);
        } else if (*t == '"') {
            t = copy_quoted(t, o);
        }
        return t;
    case '{': case '(': {
        char close = c == '{' ? '}' : ')';
        put(o, *t++);
        const char *name = t;
        while (*t && *t != '=' && *t != close) ++t;
        int inner = c == '{' && geometry_struct(name, (size_t)(t - name));
        /* 64-bit macOS knows the geometry structures by their CG names only: Core Animation gives nil between two {_NSRect} */
        if (inner && (!strncmp(name, "_NSRect", 7) || !strncmp(name, "_NSPoint", 8) || !strncmp(name, "_NSSize", 7))) {
            put(o, 'C');
            put(o, 'G');
            name += 3;
        }
        while (name < t) put(o, *name++);
        if (*t == '=') {
            put(o, *t++);
            while (*t && *t != close) {
                if (*t == '"') t = copy_quoted(t, o);
                else t = widen(t, inner, o);
            }
        }
        if (*t == close) put(o, *t++);
        return t;
    }
    case '[':
        put(o, *t++);
        while (isdigit((unsigned char)*t)) put(o, *t++);
        t = widen(t, geometry, o);
        if (*t == ']') put(o, *t++);
        return t;
    case 'b':
        put(o, *t++);
        while (isdigit((unsigned char)*t)) put(o, *t++);
        return t;
    default:
        put(o, c);
        return t + 1;
    }
}

void otype_host_from_guest(const char *guest, char *out, size_t size)
{
    struct out o = {out, size};
    const char *args[64];
    int n = otype_method_args(guest, args, 64);
    for (int k = 0; k < n; ++k) widen(args[k], 0, &o);
    *o.p = '\0';
}

/* the old names of the geometry structures, which AppKit's and Foundation's methods still showed in 32 bits */
void otype_old_struct_names(const char *from, char *out, size_t size)
{
    size_t n = 0;
    while (*from && n + 8 < size) {
        int k = !strncmp(from, "{CGRect=", 8) ? 7 : !strncmp(from, "{CGPoint=", 9) ? 8 : !strncmp(from, "{CGSize=", 8) ? 7 : 0;
        if (k) {
            n += (size_t)snprintf(out + n, size - n, "{_NS%.*s", k - 3, from + 3);
            from += k;
        } else {
            out[n++] = *from++;
        }
    }
    out[n] = '\0';
}
