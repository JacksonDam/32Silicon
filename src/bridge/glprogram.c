#include "glcontext.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int is_arb_program(const char *source, size_t size)
{
    return size >= 10 && (!memcmp(source, "!!ARBvp1.0", 10) || !memcmp(source, "!!ARBfp1.0", 10));
}

static int is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static const char *skip_blank(const char *p, const char *end)
{
    while (p < end && is_blank(*p)) ++p;
    return p;
}

static const char *trim_end(const char *start, const char *p)
{
    while (p > start && is_blank(p[-1])) --p;
    return p;
}

static const char *line_end(const char *p, const char *end)
{
    while (p < end && *p != '\n' && *p != '\r') ++p;
    return p;
}

struct unary {
    const char *dst;
    size_t dst_size;
    const char *src;
    size_t src_size;
};

/* a whole statement, from its opcode to its semicolon */
static int parse_unary(const char *p, const char *end, const char *opcode, struct unary *out)
{
    if (end - p < 5 || memcmp(p, opcode, 3) || !is_blank(p[3]) || end[-1] != ';') return 0;
    --end;
    const char *dst = skip_blank(p + 4, end), *comma = memchr(dst, ',', (size_t)(end - dst));
    if (!comma) return 0;
    const char *src = skip_blank(comma + 1, end);
    out->dst = dst;
    out->dst_size = (size_t)(trim_end(dst, comma) - dst);
    out->src = src;
    out->src_size = (size_t)(trim_end(src, end) - src);
    return out->dst_size && out->src_size;
}

struct text {
    char *data;
    size_t size;
    size_t capacity;
};

static void append(struct text *t, const char *data, size_t size)
{
    if (t->size + size + 1 > t->capacity) {
        t->capacity = (t->size + size + 1) * 2;
        t->data = realloc(t->data, t->capacity);
    }
    memcpy(t->data + t->size, data, size);
    t->size += size;
    t->data[t->size] = '\0';
}

static void appendf(struct text *t, const char *format, ...) __attribute__((format(printf, 2, 3)));

static void appendf(struct text *t, const char *format, ...)
{
    char buffer[1024];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (n > 0) append(t, buffer, (size_t)n < sizeof(buffer) ? (size_t)n : sizeof(buffer) - 1);
}

/* up to the last OPTION: nothing may be declared before it, but there can be comments */
static size_t header_size(const char *source, size_t size)
{
    const char *end = source + size, *after = source + 10;
    for (const char *p = after;;) {
        p = skip_blank(p, end);
        if (p < end && *p == '#') {
            p = line_end(p, end);
            continue;
        }
        if (end - p < 7 || memcmp(p, "OPTION", 6) || !is_blank(p[6])) return (size_t)(after - source);
        const char *semicolon = memchr(p, ';', (size_t)(end - p));
        if (!semicolon) return (size_t)(after - source);
        after = p = semicolon + 1;
    }
}

static const char *label_end(const char *start, const char *end)
{
    const char *p = start;
    while (p < end && (isalnum((unsigned char)*p) || *p == '_' || *p == '$')) ++p;
    if (p == start) return NULL;
    p = skip_blank(p, end);
    return p < end && *p == ':' ? p + 1 : NULL;
}

char *s32_arb_guard_math(const char *source, size_t size, size_t *out_size)
{
    if (!source || !is_arb_program(source, size)) return NULL;
    const char *end = source + size;
    struct unary u;
    int found = 0;
    struct text t = {0};
    size_t head = header_size(source, size);
    append(&t, source, head);
    static const char declarations[] = "\nPARAM s32_math_guard = { 1e-20, -2, 1, 0 };\nTEMP s32_math_scratch;\n";
    append(&t, declarations, sizeof(declarations) - 1);
    for (const char *p = source + head; p < end;) {
        const char *start = skip_blank(p, end), *next = start, *label = label_end(start, end);
        append(&t, p, (size_t)(start - p));
        if (start < end && *start == '#') next = line_end(start, end);
        else if (label) next = label;
        else {
            while (next < end && *next != ';' && *next != '#') ++next;
            if (next < end && *next == ';') ++next;
        }
        if (parse_unary(start, next, "RSQ", &u)) {
            appendf(&t,
                    "ABS s32_math_scratch.x, %.*s;\n"
                    "MAX s32_math_scratch.x, s32_math_scratch.x, s32_math_guard.x;\n"
                    "RSQ %.*s, s32_math_scratch.x;",
                    (int)u.src_size, u.src, (int)u.dst_size, u.dst);
            found = 1;
        } else if (parse_unary(start, next, "RCP", &u)) {
            appendf(&t,
                    "MOV s32_math_scratch.x, %.*s;\n"
                    "SLT s32_math_scratch.y, s32_math_scratch.x, s32_math_guard.w;\n"
                    "ABS s32_math_scratch.x, s32_math_scratch.x;\n"
                    "MAX s32_math_scratch.x, s32_math_scratch.x, s32_math_guard.x;\n"
                    "RCP s32_math_scratch.x, s32_math_scratch.x;\n"
                    "MAD s32_math_scratch.y, s32_math_scratch.y, s32_math_guard.y, s32_math_guard.z;\n"
                    "MUL %.*s, s32_math_scratch.x, s32_math_scratch.y;",
                    (int)u.src_size, u.src, (int)u.dst_size, u.dst);
            found = 1;
        } else {
            append(&t, start, (size_t)(next - start));
        }
        p = next;
    }
    if (!found) {
        free(t.data);
        return NULL;
    }
    *out_size = t.size;
    return t.data;
}

char *s32_arb_plain_shadow_targets(const char *source, size_t size, size_t *out_size)
{
    if (!source || size < 10 || memcmp(source, "!!ARBfp1.0", 10)) return NULL;
    char *out = malloc(size + 1);
    size_t used = 0;
    int rewrites = 0;
    for (size_t k = 0; k < size;) {
        if (size - k > 8 && !memcmp(source + k, "SHADOW", 6) &&
            (!memcmp(source + k + 6, "1D", 2) || !memcmp(source + k + 6, "2D", 2) ||
             (size - k >= 10 && !memcmp(source + k + 6, "RECT", 4)))) {
            size_t back = used;
            while (back > 0 && (out[back - 1] == ' ' || out[back - 1] == '\t')) --back;
            if (back > 0 && out[back - 1] == ',') {
                k += 6;
                ++rewrites;
                continue;
            }
        }
        out[used++] = source[k++];
    }
    out[used] = '\0';
    if (!rewrites) {
        free(out);
        return NULL;
    }
    *out_size = used;
    return out;
}
