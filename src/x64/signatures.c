#include "call.h"
#include "../log.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* A signature is written like a method's type encoding, the result first, with these additions:
     F(...)            a pointer to a function with that signature
     G(8:F(...)16:...) a pointer to a structure with functions at these offsets
     &                 a va_list
     @?<...>           a block with that signature, itself included
     W16               a vector of 16 bytes
     X Y               a number of 8 bytes that has 2 where arm64 has 1, or 1 for 0, and the other way round
     jD                a complex long double
     {#12,2,I0,*4}     a structure of 12 bytes, aligned to 2, with an int at 0 and a pointer at 4
     ~w1 ~p2 ~a2 ~l2 ~s1 ~t1 ~z1 ~d ~   variable arguments: one word; the format is argument 2, counted from 0, a C string, an
                       object or wide characters; a scanf format, the same of wide characters; pointers up to an empty one and one
                       more; doubles; not known */

enum { LEAVES = 32, PIECES = 8, ARGUMENTS = 64 };

struct leaf {
    uint32_t offset;
    char kind; /* i u f d W D, u for pointers */
    uint8_t size;
};

struct type {
    char kind; /* as a leaf, or v, { for structures, F G @ &  */
    uint32_t size, align;
    unsigned count;
    int more_leaves;
    struct leaf leaf[LEAVES];
    const void *more;
};

struct piece {
    uint8_t stack;
    uint16_t at, offset, size;
};

struct place {
    int memory; /* the structure itself on the Intel stack, a pointer to it natively */
    unsigned count;
    struct piece piece[PIECES];
};

static const char *parse(const char *p, const char *end, struct type *t);

static void add_leaf(struct type *t, uint32_t offset, char kind, uint32_t size)
{
    if (t->count == LEAVES) t->more_leaves = 1;
    else t->leaf[t->count++] = (struct leaf){offset, kind, (uint8_t)size};
}

static void scalar(struct type *t, char kind, uint32_t size)
{
    t->kind = kind;
    t->size = t->align = size;
    t->count = 0;
    add_leaf(t, 0, kind, size);
}

static uint32_t number(const char **p, const char *end)
{
    uint32_t n = 0;
    while (*p < end && **p >= '0' && **p <= '9') n = n * 10 + (uint32_t)(*(*p)++ - '0');
    return n;
}

static const char *closing(const char *p, const char *end) /* p is behind the opening bracket */
{
    int depth = 1;
    for (; p < end; ++p) {
        if (*p == '"') {
            const char *quote = memchr(p + 1, '"', (size_t)(end - p - 1));
            if (!quote) return end;
            p = quote;
        } else if (strchr("({[<", *p)) {
            ++depth;
        } else if (strchr(")}]>", *p) && --depth == 0) {
            return p;
        }
    }
    return end;
}

static void join(struct type *whole, const struct type *part, uint32_t offset)
{
    for (unsigned k = 0; k < part->count; ++k) add_leaf(whole, offset + part->leaf[k].offset, part->leaf[k].kind, part->leaf[k].size);
    whole->more_leaves |= part->more_leaves;
}

static const char *exact_structure(const char *p, const char *end, struct type *t)
{
    t->size = number(&p, end);
    if (p < end) ++p;
    t->align = number(&p, end);
    while (p < end && *p == ',') {
        struct type part;
        p = parse(p + 1, end, &part);
        if (p < end && *p == '.') ++p;
        join(t, &part, number(&p, end));
    }
    return p < end ? p + 1 : end;
}

static const char *aggregate(const char *p, const char *end, struct type *t, int is_union)
{
    const char *stop = closing(p, end);
    *t = (struct type){.kind = '{', .align = 1};
    if (p < stop && *p == '#') return exact_structure(p + 1, stop + (stop < end), t);
    const char *equals = p;
    while (equals < stop && *equals != '=' && *equals != '{' && *equals != '(') {
        if (*equals == '<') equals = closing(equals + 1, stop);
        if (equals < stop) ++equals;
    }
    uint32_t bits = 0;
    if (equals < stop && *equals == '=') {
        for (p = equals + 1; p < stop;) {
            if (*p == '"') {
                const char *quote = memchr(p + 1, '"', (size_t)(stop - p - 1));
                p = quote ? quote + 1 : stop;
                continue;
            }
            if (*p == 'b') {
                ++p;
                uint32_t width = number(&p, stop);
                if (!width) bits = 0;
                for (uint32_t left = width; left;) {
                    if (!bits || is_union) {
                        add_leaf(t, is_union ? 0 : t->size, 'u', 1);
                        if (!is_union) ++t->size;
                        else if ((width + 7) / 8 > t->size) t->size = (width + 7) / 8;
                        bits = 8;
                    }
                    uint32_t now = left < bits ? left : bits;
                    left -= now;
                    bits -= now;
                    if (is_union) break;
                }
                if (t->align < 4) t->align = 4;
                continue;
            }
            bits = 0;
            struct type part;
            const char *next = parse(p, stop, &part);
            if (next == p) break;
            p = next;
            if (!part.align) continue;
            uint32_t offset = is_union ? 0 : (t->size + part.align - 1) / part.align * part.align;
            join(t, &part, offset);
            if (offset + part.size > t->size) t->size = offset + part.size;
            if (part.align > t->align) t->align = part.align;
        }
    }
    t->size = (t->size + t->align - 1) / t->align * t->align;
    return stop < end ? stop + 1 : end;
}

static const struct x64_callbacks *callbacks(const char *p, const char *end)
{
    unsigned count = 0;
    struct x64_callbacks *list = calloc(1, sizeof(*list) + 32 * sizeof(list->at[0]));
    while (p < end && count < 32) {
        list->at[count].offset = (uint16_t)number(&p, end);
        if (end - p < 3) break;
        p += 3; /* :F( */
        const char *stop = closing(p, end);
        list->at[count++].how = x64_signature_text(p, (size_t)(stop - p));
        p = stop + 1;
    }
    list->count = count;
    return list;
}

static const char *parse(const char *p, const char *end, struct type *t)
{
    *t = (struct type){0};
    while (p < end && strchr("rnNoORVA+", *p)) ++p;
    if (p >= end) return p;
    char c = *p++;
    switch (c) {
    case 'v': t->kind = 'v'; break;
    case 'c': scalar(t, 'i', 1); break;
    case 'C': case 'B': scalar(t, 'u', 1); break;
    case 's': scalar(t, 'i', 2); break;
    case 'S': scalar(t, 'u', 2); break;
    case 'i': case 'l': scalar(t, 'i', 4); break;
    case 'I': case 'L': scalar(t, 'u', 4); break;
    case 'q': scalar(t, 'i', 8); break;
    case 'Q': case '#': case ':': case '*': scalar(t, 'u', 8); break;
    case 'f': scalar(t, 'f', 4); break;
    case 'd': scalar(t, 'd', 8); break;
    case 'D':
        scalar(t, 'D', 16);
        break;
    case 't': case 'T':
        *t = (struct type){.kind = '{', .size = 16, .align = 16};
        add_leaf(t, 0, 'u', 8);
        add_leaf(t, 8, 'u', 8);
        break;
    case 'j': {
        struct type part;
        p = parse(p, end, &part);
        *t = (struct type){.kind = part.kind == 'D' ? 'J' : '{', .size = 2 * part.size, .align = part.align};
        join(t, &part, 0);
        join(t, &part, part.size);
        break;
    }
    case 'W': scalar(t, 'W', number(&p, end)); return p;
    case 'X': case 'Y':
        scalar(t, 'u', 8);
        t->kind = c;
        t->more = (const void *)(uintptr_t)(c == 'X' ? 3 : 1);
        break;
    case '@':
        scalar(t, 'u', 8);
        if (p < end && *p == '?') {
            t->kind = '@';
            if (++p < end && *p == '<') {
                const char *stop = closing(p + 1, end);
                t->more = x64_signature_text(p + 1, (size_t)(stop - p - 1));
                p = stop < end ? stop + 1 : end;
            }
        } else if (p < end && *p == '"') {
            const char *quote = memchr(p + 1, '"', (size_t)(end - p - 1));
            p = quote ? quote + 1 : end;
        }
        break;
    case '^':
        if (p < end && *p == '?') {
            ++p;
            scalar(t, 'u', 8);
            t->kind = 'F';
        } else {
            struct type pointed;
            p = parse(p, end, &pointed);
            scalar(t, 'u', 8);
        }
        break;
    case '[': {
        uint32_t count = number(&p, end);
        const char *stop = closing(p, end);
        struct type part;
        parse(p, stop, &part);
        *t = (struct type){.kind = '{', .size = count * part.size, .align = part.align};
        for (uint32_t k = 0; k < count && k <= LEAVES; ++k) join(t, &part, k * part.size);
        p = stop < end ? stop + 1 : end;
        break;
    }
    case '{': p = aggregate(p, end, t, 0); break;
    case '(': p = aggregate(p, end, t, 1); break;
    case 'F': case 'G': {
        const char *stop = closing(p + 1, end);
        scalar(t, 'u', 8);
        t->kind = c;
        t->more = c == 'F' ? (const void *)x64_signature_text(p + 1, (size_t)(stop - p - 1)) : callbacks(p + 1, stop);
        p = stop < end ? stop + 1 : end;
        break;
    }
    case '&':
        scalar(t, 'u', 8);
        t->kind = '&';
        break;
    default: break;
    }
    return p;
}

static int is_vector(char kind) { return kind == 'f' || kind == 'd' || kind == 'W'; }

/* one to four numbers of the same kind, which go to vector registers one by one */
static unsigned same_floats(const struct type *t)
{
    if (t->more_leaves || !t->count || !is_vector(t->leaf[0].kind) || t->leaf[0].size > 16 || t->leaf[0].size < 4) return 0;
    if (t->leaf[0].kind == 'W' && t->leaf[0].size < 8) return 0;
    uint32_t size = t->leaf[0].size;
    for (unsigned k = 0; k < t->count; ++k)
        if (t->leaf[k].kind != t->leaf[0].kind || t->leaf[k].size != size || t->leaf[k].offset % size) return 0;
    return t->size <= 4 * size && t->size % size == 0 ? t->size / size : 0;
}

static void piece(struct place *w, int stack, unsigned at, unsigned offset, unsigned size)
{
    w->piece[w->count++] = (struct piece){(uint8_t)stack, (uint16_t)at, (uint16_t)offset, (uint16_t)size};
}

/* What an Intel function expects: 0 memory, otherwise the classes of the eight-byte parts, i or x, or X for a whole vector */
static int classify(const struct type *t, char part[2])
{
    if (t->size > 16 || t->more_leaves || !t->size) return 0;
    part[0] = part[1] = t->size > 8 ? 'x' : 0;
    part[0] = 'x';
    for (unsigned k = 0; k < t->count; ++k) {
        const struct leaf *l = &t->leaf[k];
        if (l->offset % l->size || l->size > 16 || l->kind == 'D') return 0;
        if (l->size == 16) {
            part[0] = 'X';
            part[1] = 0;
            return 1;
        }
        if (!is_vector(l->kind) || (l->kind == 'W' && l->size < 8)) part[l->offset / 8] = 'i';
    }
    return part[1] ? 2 : 1;
}

struct intel {
    unsigned integers, vectors, stack;
};

static const uint8_t order[] = {X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9};
#define REGISTER(n) (offsetof(struct x64_cpu, r) + 8 * (n))
#define VECTOR(n) (offsetof(struct x64_cpu, x) + 16 * (n))
#define HOST_REGISTER(n) (offsetof(struct x64_host, x) + 8 * (n))
#define HOST_VECTOR(n) (offsetof(struct x64_host, q) + 16 * (n))

static void intel_place(struct intel *s, const struct type *t, struct place *w)
{
    char part[2];
    int parts = classify(t, part);
    unsigned integers = 0, vectors = 0;
    *w = (struct place){0};
    for (int k = 0; k < parts; ++k) part[k] == 'i' ? ++integers : ++vectors;
    if (parts && s->integers + integers <= 6 && s->vectors + vectors <= 8) {
        for (int k = 0; k < parts; ++k) {
            unsigned size = part[k] == 'X' ? 16 : k + 1 < parts ? 8 : t->size - 8 * (unsigned)k;
            if (part[k] == 'i') piece(w, 0, REGISTER(order[s->integers++]), 8 * (unsigned)k, size);
            else piece(w, 0, VECTOR(s->vectors++), 8 * (unsigned)k, size);
        }
        return;
    }
    if (!t->size) return;
    unsigned align = t->align > 8 ? t->align : 8;
    s->stack = (s->stack + align - 1) / align * align;
    piece(w, 1, s->stack, 0, t->size);
    w->memory = t->kind == '{' || t->size > 16;
    s->stack += (t->size + 7) & ~7u;
}

struct native {
    unsigned integers, vectors, stack;
};

static unsigned on_stack(struct native *s, unsigned size, unsigned align)
{
    unsigned at = (s->stack + align - 1) / align * align;
    s->stack = at + size;
    return at;
}

static void native_place(struct native *s, const struct type *t, struct place *w)
{
    *w = (struct place){0};
    unsigned floats = same_floats(t), size = t->kind == 'D' ? 8 : t->size;
    if (!size) return;
    if (floats || t->kind == 'D' || t->kind == 'J') {
        unsigned each = floats ? t->leaf[0].size : 8;
        if (!floats) floats = t->kind == 'D' ? 1 : 2;
        if (s->vectors + floats <= 8) {
            for (unsigned k = 0; k < floats; ++k) piece(w, 0, HOST_VECTOR(s->vectors++), k * each, each);
        } else {
            s->vectors = 8;
            piece(w, 1, on_stack(s, floats * each, each), 0, floats * each);
        }
        return;
    }
    if (size > 16) {
        w->memory = 1;
        if (s->integers < 8) piece(w, 0, HOST_REGISTER(s->integers++), 0, 8);
        else piece(w, 1, on_stack(s, 8, 8), 0, 8);
        return;
    }
    if (t->kind != '{') {
        if (s->integers < 8) piece(w, 0, HOST_REGISTER(s->integers++), 0, size);
        else piece(w, 1, on_stack(s, size, size), 0, size);
        return;
    }
    unsigned words = (size + 7) / 8;
    if (t->align == 16) s->integers = (s->integers + 1) & ~1u;
    if (s->integers + words <= 8) {
        for (unsigned k = 0; k < words; ++k)
            piece(w, 0, HOST_REGISTER(s->integers++), 8 * k, k + 1 < words ? 8 : size - 8 * k);
    } else {
        s->integers = 8;
        piece(w, 1, on_stack(s, 8 * words, t->align == 16 ? 16 : 8), 0, size);
    }
}

static void add(struct x64_moves *list, struct x64_move m)
{
    list->move = realloc(list->move, (list->count + 1) * sizeof(m));
    list->move[list->count++] = m;
}

static void overlap(struct x64_moves *list, const struct place *from, const struct place *to)
{
    for (unsigned a = 0; a < from->count; ++a) {
        for (unsigned b = 0; b < to->count; ++b) {
            const struct piece *f = &from->piece[a], *g = &to->piece[b];
            unsigned start = f->offset > g->offset ? f->offset : g->offset;
            unsigned f_end = f->offset + f->size, g_end = g->offset + g->size, end = f_end < g_end ? f_end : g_end;
            if (start >= end) continue;
            add(list, (struct x64_move){M_COPY, f->stack, g->stack, (uint16_t)(f->at + start - f->offset),
                                        (uint16_t)(g->at + start - g->offset), (uint16_t)(end - start), NULL});
        }
    }
}

static void one_argument(struct x64_signature *s, const struct type *t, const struct place *intel, const struct place *native)
{
    if (!intel->count || !native->count) return;
    const struct piece *i = &intel->piece[0], *n = &native->piece[0];
    struct x64_move out = {M_COPY, i->stack, n->stack, i->at, n->at, 8, t->more};
    struct x64_move in = {M_COPY, n->stack, i->stack, n->at, i->at, 8, t->more};
    if (t->kind == 'D' || t->kind == 'J') {
        out.kind = in.kind = M_LONG_DOUBLE;
        if (t->kind == 'J') {
            struct x64_move second = out, back = in;
            second.from += 16;
            second.to += n->stack ? 8 : 16;
            back.to += 16;
            back.from += n->stack ? 8 : 16;
            add(&s->out, second);
            add(&s->in, back);
        }
    } else if (native->memory) {
        out.kind = M_ADDRESS;
        in.kind = M_CONTENTS;
        out.size = in.size = (uint16_t)t->size;
    } else if (t->kind == 'i' || t->kind == 'u') {
        if (n->stack) out.size = n->size;
        if (t->size < 8) {
            in.kind = t->kind == 'i' ? M_SIGNED : M_UNSIGNED;
            in.size = (uint16_t)t->size;
        }
    } else if (t->kind == 'X' || t->kind == 'Y') {
        out.kind = in.kind = M_EXCHANGED;
    } else if (t->kind == 'F' || t->kind == 'G' || t->kind == '@' || t->kind == '&') {
        out.kind = t->kind == 'F' ? M_FUNCTION : t->kind == 'G' ? M_CALLBACKS : t->kind == '@' ? M_BLOCK : M_VA_LIST;
        if (t->kind == 'F' || t->kind == '&') in.kind = out.kind;
    } else {
        overlap(&s->out, intel, native);
        overlap(&s->in, native, intel);
        return;
    }
    add(&s->out, out);
    add(&s->in, in);
}

static void result_places(struct x64_signature *s, const struct type *t, struct place *intel, struct place *native)
{
    char part[2];
    unsigned integers = 0, vectors = 0;
    *intel = *native = (struct place){0};
    s->result = R_REGISTERS;
    s->result_size = (uint16_t)t->size;
    if (t->kind == 'v' || !t->size) return;
    if (t->kind == 'D' || t->kind == 'J') {
        s->result = t->kind == 'D' ? R_LONG_DOUBLE : R_LONG_DOUBLES;
        return;
    }
    unsigned floats = same_floats(t);
    if (floats) {
        for (unsigned k = 0; k < floats; ++k) piece(native, 0, HOST_VECTOR(k), k * t->leaf[0].size, t->leaf[0].size);
    } else if (t->size <= 16) {
        for (unsigned k = 0; 8 * k < t->size; ++k) piece(native, 0, HOST_REGISTER(k), 8 * k, t->size - 8 * k > 8 ? 8 : t->size - 8 * k);
    }
    int parts = classify(t, part);
    for (int k = 0; k < parts; ++k) {
        unsigned size = part[k] == 'X' ? 16 : k + 1 < parts ? 8 : t->size - 8 * (unsigned)k;
        if (part[k] == 'i') piece(intel, 0, REGISTER(integers++ ? X_RDX : X_RAX), 8 * (unsigned)k, size);
        else piece(intel, 0, VECTOR(vectors++), 8 * (unsigned)k, size);
    }
    if (!parts) {
        s->result = native->count ? R_MEMORY_HERE : R_MEMORY;
        piece(intel, 1, 0, 0, t->size);
    }
}

static int same_register(unsigned guest, unsigned host)
{
    for (unsigned k = 0; k < 6; ++k)
        if (guest == REGISTER(order[k]) && host == HOST_REGISTER(k)) return 1;
    for (unsigned k = 0; k < 8; ++k)
        if (guest == VECTOR(k) && host == HOST_VECTOR(k)) return 1;
    return 0;
}

/* the moves are among those that the default rule makes */
static int by_default(const struct x64_moves *list, int in)
{
    for (unsigned k = 0; k < list->count; ++k) {
        const struct x64_move *m = &list->move[k];
        if (m->kind != M_COPY && !(in && m->size <= 4 && !m->from_stack && !m->to_stack && m->kind != M_CONTENTS)) return 0;
        unsigned guest = in ? m->to : m->from, host = in ? m->from : m->to;
        int guest_stack = in ? m->to_stack : m->from_stack, host_stack = in ? m->from_stack : m->to_stack;
        if (!guest_stack && !host_stack) {
            if (!same_register(guest, host)) return 0;
        } else if (guest_stack && !host_stack) {
            if (guest / 8 > 1 || host != HOST_REGISTER(6 + guest / 8)) return 0;
        } else if (!guest_stack || m->size != 8 || guest != host + 16 || host >= 64) {
            return 0;
        }
    }
    return 1;
}

static int default_result(const struct x64_moves *list)
{
    for (unsigned k = 0; k < list->count; ++k) {
        const struct x64_move *m = &list->move[k];
        if (m->kind != M_COPY || !((m->from == HOST_REGISTER(0) && m->to == REGISTER(X_RAX)) || (m->from == HOST_REGISTER(1) && m->to == REGISTER(X_RDX)) ||
                                   (m->from == HOST_VECTOR(0) && m->to == VECTOR(0)) || (m->from == HOST_VECTOR(1) && m->to == VECTOR(1)))) {
            return 0;
        }
    }
    return 1;
}

static void variable(struct x64_signature *s, const char *p, const char *end)
{
    char how = p < end ? *p++ : 0;
    s->format = (uint16_t)number(&p, end);
    s->text_format = how == 'a' ? 1 : how == 'l' || how == 't' ? 2 : 0;
    s->varies = how == 'w' ? V_WORDS : how == 'p' || how == 'a' || how == 'l' ? V_PRINTF : how == 's' || how == 't' ? V_SCANF :
                how == 'z' ? V_SENTINEL : how == 'c' ? V_PAIRS : how == 'd' ? V_DOUBLES : V_UNKNOWN;
}

static struct x64_signature *build(const char *text)
{
    const char *p = text, *end = text + strlen(text);
    struct x64_signature *s = calloc(1, sizeof(*s));
    struct type t;
    struct place intel, native;
    struct intel i = {0};
    struct native n = {0};
    struct {
        uint16_t at, stack;
    } where[ARGUMENTS] = {0};
    s->text = text;
    p = parse(p, end, &t);
    number(&p, end);
    result_places(s, &t, &intel, &native);
    int result_kind = t.kind;
    if (s->result == R_REGISTERS || s->result == R_MEMORY_HERE) {
        overlap(&s->back, &native, &intel);
        overlap(&s->give, &intel, &native);
        if (s->give.count == 1 && t.size < 4 && (t.kind == 'i' || t.kind == 'u'))
            s->give.move[0].kind = t.kind == 'i' ? M_SIGNED : M_UNSIGNED;
        else if (s->back.count == 1 && (t.kind == 'i' || t.kind == 'u' || t.kind == 'F'))
            s->back.move[0].size = s->give.move[0].size = 8;
        if (t.kind == 'F' || t.kind == 'X' || t.kind == 'Y') {
            s->give.move[0].kind = s->back.move[0].kind = t.kind == 'F' ? M_FUNCTION : M_EXCHANGED;
            s->give.move[0].more = s->back.move[0].more = t.more;
        }
    }
    if (s->result == R_MEMORY || s->result == R_MEMORY_HERE) i.integers = 1;
    unsigned count = 0;
    while (p < end && *p != '~') {
        const char *next = parse(p, end, &t);
        if (next == p) break;
        p = next;
        number(&p, end);
        if (t.kind == '{' && text[0] != '~' && next[-1] == ']') scalar(&t, 'u', 8); /* an array is passed as its address */
        intel_place(&i, &t, &intel);
        native_place(&n, &t, &native);
        one_argument(s, &t, &intel, &native);
        if (count < ARGUMENTS && intel.count) {
            where[count].at = intel.piece[0].at;
            where[count].stack = intel.piece[0].stack;
        }
        ++count;
    }
    if (p < end && *p == '~') variable(s, p + 1, end);
    if (s->format < ARGUMENTS) {
        s->format_at = where[s->format].at;
        s->format_stack = where[s->format].stack;
    }
    s->integers = (uint8_t)i.integers;
    s->vectors = (uint8_t)i.vectors;
    s->guest_stack = (uint16_t)i.stack;
    s->host_stack = (uint16_t)((n.stack + 7) & ~7u);
    int simple = s->result == R_REGISTERS && !s->varies;
    s->plain_out = simple && by_default(&s->out, 0) && default_result(&s->back) && result_kind != 'F';
    s->plain_in = simple && by_default(&s->in, 1) && default_result(&s->back);
    for (unsigned k = 0; k < s->in.count; ++k) s->widens |= s->in.move[k].kind != M_COPY && s->in.move[k].size < 4;
    if (s->plain_in && s->give.count && s->give.move[0].kind != M_COPY) {
        const struct x64_move *m = &s->give.move[0];
        int narrow = (m->kind == M_SIGNED || m->kind == M_UNSIGNED) && m->size <= 2;
        s->narrow = narrow ? (uint8_t)((m->size == 1 ? N_U8 : N_U16) + (m->kind == M_SIGNED)) : N_NOT;
        s->plain_in = (uint8_t)narrow;
    }
    return s;
}

static struct x64_signature **known;
static size_t known_size, known_count;
static pthread_mutex_t known_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

void x64_signatures_fork(int when)
{
    if (when == FORK_BEFORE) pthread_mutex_lock(&known_lock);
    else if (when == FORK_PARENT) pthread_mutex_unlock(&known_lock);
    else known_lock = (pthread_mutex_t)PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
}

static uint64_t text_hash(const char *text, size_t length)
{
    uint64_t h = 0xcbf29ce484222325;
    for (size_t k = 0; k < length; ++k) h = (h ^ (uint8_t)text[k]) * 0x100000001b3;
    return h ^ h >> 29;
}

const struct x64_signature *x64_signature_text(const char *text, size_t length)
{
    pthread_mutex_lock(&known_lock);
    uint64_t hash = text_hash(text, length);
    struct x64_signature *found = NULL;
    for (size_t k = hash; known_size; ++k) {
        struct x64_signature *s = known[k & (known_size - 1)];
        if (!s) break;
        if (!strncmp(s->text, text, length) && !s->text[length]) {
            found = s;
            break;
        }
    }
    if (!found) {
        found = build(strndup(text, length));
        if (known_count * 2 >= known_size) {
            size_t size = known_size ? 2 * known_size : 1024;
            struct x64_signature **larger = calloc(size, sizeof(*larger));
            for (size_t k = 0; k < known_size; ++k) {
                if (!known[k]) continue;
                size_t at = text_hash(known[k]->text, strlen(known[k]->text));
                while (larger[at & (size - 1)]) ++at;
                larger[at & (size - 1)] = known[k];
            }
            free(known);
            known = larger;
            known_size = size;
        }
        size_t at = hash;
        while (known[at & (known_size - 1)]) ++at;
        known[at & (known_size - 1)] = found;
        ++known_count;
    }
    pthread_mutex_unlock(&known_lock);
    return found;
}

const struct x64_signature *x64_signature_objc(const char *types)
{
    return types && *types ? x64_signature_text(types, strlen(types)) : NULL;
}

struct described {
    const char *name, *how;
};

static const struct described functions[] = {
#include "signatures_generated.h"
};

static const struct described methods[] = {
#include "signatures_methods.h"
};

static const char *look_up(const struct described *list, size_t count, const char *name)
{
    size_t low = 0, high = count;
    while (low < high) {
        size_t middle = (low + high) / 2;
        int order = strcmp(name, list[middle].name);
        if (!order) return list[middle].how;
        if (order < 0) high = middle;
        else low = middle + 1;
    }
    return NULL;
}

static const char *name_of(uint64_t function)
{
    Dl_info info;
    return dladdr((void *)function, &info) && (uint64_t)info.dli_saddr == function ? info.dli_sname : NULL;
}

const struct x64_signature *x64_signature_of(uint64_t host_function)
{
    const char *name = name_of(host_function), *how = name ? look_up(functions, sizeof(functions) / sizeof(functions[0]), name) : NULL;
    return how ? x64_signature_objc(how) : NULL;
}

/* One function can have several names, and Intel's sin and sinl take their arguments in different places. */
uint64_t x64_by_name(const char *name, uint64_t address)
{
    const char *how = look_up(functions, sizeof(functions) / sizeof(functions[0]), name), *first = how ? name_of(address) : NULL;
    if (!how || (first && !strcmp(first, name))) return address;
    const char *other = first ? look_up(functions, sizeof(functions) / sizeof(functions[0]), first) : NULL;
    return other && !strcmp(other, how) ? address : x64_alias(address, x64_signature_objc(how));
}

static unsigned vectors_in(const struct type *t)
{
    unsigned count = 0;
    for (unsigned k = 0; k < t->count; ++k) count += t->leaf[k].kind == 'W';
    return count;
}

/* Compilers write nothing for a vector. Other classes have methods of the same name: how is meant only when it says what
   types says and more. */
static int completes(const char *how, const char *types)
{
    const char *end = how + strlen(how), *types_end = types + strlen(types);
    while (how < end && *how != '~') {
        struct type t, said;
        how = parse(how, end, &t);
        if (t.kind == 'W') continue;
        number(&types, types_end);
        if (types == types_end) return 0;
        types = parse(types, types_end, &said);
        unsigned vectors = vectors_in(&t);
        int array = types[-1] == ']';
        if (vectors ? said.kind != '{' || said.count != t.count - vectors : (array ? 8 : said.size) != t.size) return 0;
        if (!array && !vectors && t.count && said.count && is_vector(t.leaf[0].kind) != is_vector(said.leaf[0].kind)) return 0;
    }
    number(&types, types_end);
    return types == types_end;
}

const char *x64_numbers_method(const char *selector, int (*is)(const char *class, void *context), void *context)
{
    static const struct {
        const char *class, *selector, *how;
    } list[] = {
#include "signatures_numbers.h"
    };
    for (size_t k = 0; k < sizeof(list) / sizeof(list[0]); ++k)
        if (!strcmp(list[k].selector, selector) && is(list[k].class, context)) return list[k].how;
    return NULL;
}

const struct x64_signature *x64_signature_method(const char *selector, const char *types)
{
    const char *how = look_up(methods, sizeof(methods) / sizeof(methods[0]), selector);
    return x64_signature_objc(how && (!types || completes(how, types)) ? how : types);
}
