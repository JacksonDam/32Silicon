#include "fixes.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xlocale.h>

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Garry's Mod (Steam app 4000), the 32-bit Mac build of 2026, bin/libtogl.dylib.

   The library turns Direct3D's shaders into GLSL and knows only shader model 2, which is all the game itself has on the
   Mac. Most shaders that mods bring are shader model 3. The library loses its place in them: some become text that
   doesn't compile, others end the game with "GetSwizzleComponentVectorIndex( '.' ) - invalid parameter".

   The fix translates those shaders, and those of model 2 with an instruction or an output that the library lacks. Constants,
   textures, attributes and what goes from a vertex to a pixel shader keep the library's names, so either kind works
   with the library's translations of the game's shaders. */

enum {
    OP_NOP = 0, OP_MOV, OP_ADD, OP_SUB, OP_MAD, OP_MUL, OP_RCP, OP_RSQ, OP_DP3, OP_DP4, OP_MIN, OP_MAX, OP_SLT, OP_SGE,
    OP_EXP, OP_LOG, OP_LIT, OP_DST, OP_LRP, OP_FRC, OP_M4X4, OP_M4X3, OP_M3X4, OP_M3X3, OP_M3X2, OP_CALL, OP_CALLNZ,
    OP_LOOP, OP_RET, OP_ENDLOOP, OP_LABEL, OP_DCL, OP_POW, OP_CRS, OP_SGN, OP_ABS, OP_NRM, OP_SINCOS, OP_REP, OP_ENDREP,
    OP_IF, OP_IFC, OP_ELSE, OP_ENDIF, OP_BREAK, OP_BREAKC, OP_MOVA, OP_DEFB, OP_DEFI,
    OP_TEXKILL = 65, OP_TEX, OP_EXPP = 78, OP_LOGP, OP_DEF = 81, OP_CMP = 88, OP_DP2ADD = 90, OP_DSX, OP_DSY, OP_TEXLDD,
    OP_SETP, OP_TEXLDL, OP_BREAKP, OP_COMMENT = 0xfffe, OP_END = 0xffff,
};

enum {
    R_TEMP = 0, R_INPUT, R_CONST, R_ADDRESS, R_RASTER, R_OLD_COLOR, R_OUTPUT, R_INT, R_COLOR, R_DEPTH, R_SAMPLER, R_BOOL = 14, R_LOOP,
    R_MISC = 17, R_PREDICATE = 19,
};

enum { USE_POSITION = 0, USE_PSIZE = 4, USE_TEXCOORD = 5, USE_COLOR = 10, USE_FOG = 11 };
enum { MOD_NEG = 1, MOD_ABS = 11, MOD_ABSNEG = 12, MOD_NOT = 13 };
enum { SAMPLER_2D = 2, SAMPLER_CUBE, SAMPLER_3D };
enum { FIX_Z = 2, FIX_Y = 4, CLIP_PLANES = 8 };

enum {
    PIXEL = 0xffff,
    VERTEX = 0xfffe,
    DIRECT3D_11 = 0x43425844, /* "DXBC" */
    PREDICATED = 1 << 28,
    RELATIVE = 1 << 13,
    ALL = 15,
    REGISTERS = 32,
    CONSTANTS = 256,
    DEEPEST = 32,
    MOST_CALLS = 4, /* in each other, Direct3D's limit */
    LARGEST = 1 << 17, /* text that may still grow by a call */
    LAST_CONSTANT = 218, /* the last one the library sends for c[a0.x] */
    LONGEST = 600,
    LENGTH = 9056, /* the library's function */
    POINT_SIZE = R_RASTER << 28 | 2,
};

static const uint32_t HASH = 0xda1ff7fe;

struct text {
    char *p;
    size_t length, size;
};

struct piece {
    char s[LONGEST];
};

struct operand {
    char name[48];
    uint8_t type, number, mask, modifier, part[4], saturate, scalar;
};

struct shader {
    struct text body;
    int pixel, major, lod, failed, depth, branches, calls;
    const uint32_t *code;
    uint32_t shadow, centroid, temps, predicates, address, place, face, highest, ints, bools;
    uint8_t defined[32], sampler[16];
    int32_t defined_int[16][3];
    uint32_t has_int, has_bool, defined_bool;
    struct port {
        uint8_t use, index, number, mask;
    } in[REGISTERS], out[REGISTERS];
    unsigned ins, outs;
    uint8_t loop[DEEPEST]; /* whether it counts aL */
};

static void block(struct shader *s, const uint32_t *code);

static uint32_t library_translation;

static __attribute__((format(printf, 1, 2))) struct piece text(const char *format, ...)
{
    struct piece r;
    va_list list;
    va_start(list, format);
    vsnprintf_l(r.s, sizeof(r.s), NULL, format, list);
    va_end(list);
    return r;
}

static __attribute__((format(printf, 2, 3))) void add(struct text *t, const char *format, ...)
{
    va_list list;
    va_start(list, format);
    int length = vsnprintf_l(NULL, 0, NULL, format, list);
    va_end(list);
    if (length < 0) return;
    if (t->length + (size_t)length + 1 > t->size) {
        size_t size = 2 * (t->length + (size_t)length) + 4096;
        char *p = realloc(t->p, size);
        if (!p) return;
        t->p = p;
        t->size = size;
    }
    va_start(list, format);
    vsnprintf_l(t->p + t->length, t->size - t->length, NULL, format, list);
    va_end(list);
    t->length += (size_t)length;
}

static void fail(struct shader *s, const char *what, uint32_t number)
{
    if (!s->failed) s32_warn("a mod's shader draws nothing, because it has %s %u, which has no translation", what, number);
    s->failed = 1;
}

static unsigned width(unsigned mask)
{
    return (unsigned)__builtin_popcount(mask);
}

static struct piece number(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, sizeof(f));
    if (isnan(f)) f = 0;
    if (isinf(f)) f = f > 0 ? 3.402823466e38f : -3.402823466e38f;
    struct piece r = text("%.9g", (double)f);
    if (!strpbrk(r.s, ".e")) strcat(r.s, ".0");
    return r;
}

static struct piece broadcast(struct piece scalar, unsigned n)
{
    return n > 1 ? text("vec%u(%s)", n, scalar.s) : scalar;
}

static struct piece parts(unsigned mask)
{
    struct piece r = {""};
    char *p = r.s;
    if (mask == ALL) return r;
    *p++ = '.';
    for (unsigned k = 0; k < 4; ++k)
        if (mask >> k & 1) *p++ = "xyzw"[k];
    *p = 0;
    return r;
}

/* the value of a source for the parts of the destination in the mask */
static struct piece pick(const struct operand *o, unsigned mask)
{
    char swizzle[6] = ".", *p = swizzle + 1;
    for (unsigned k = 0; k < 4; ++k)
        if (mask >> k & 1) *p++ = "xyzw"[o->part[k]];
    *p = 0;
    if (o->scalar || !strcmp(swizzle, ".xyzw")) swizzle[0] = 0;
    switch (o->modifier) {
    case MOD_NEG: return text("-%s%s", o->name, swizzle);
    case MOD_ABS: return text("abs(%s%s)", o->name, swizzle);
    case MOD_ABSNEG: return text("-abs(%s%s)", o->name, swizzle);
    case MOD_NOT: return text("!%s%s", o->name, swizzle);
    default: return text("%s%s", o->name, swizzle);
    }
}

static void name_register(struct shader *s, struct operand *o, const char *relative)
{
    unsigned n = o->number;
    const char *kind = NULL;
    switch (o->type) {
    case R_TEMP:
        kind = "r";
        s->temps |= 1u << (n & 31);
        break;
    case R_INPUT:
        if (s->pixel && s->major < 3) {
            snprintf(o->name, sizeof(o->name), "%s", n ? "gl_SecondaryColor" : "gl_Color");
            return;
        }
        kind = "v";
        break;
    case R_CONST:
        if (relative) {
            snprintf(o->name, sizeof(o->name), "%s[%s + %u]", s->pixel ? "pc" : "vc", relative, n);
            s->highest = LAST_CONSTANT;
            return;
        }
        if (s->defined[n / 8] >> n % 8 & 1) {
            kind = "d";
            break;
        }
        snprintf(o->name, sizeof(o->name), "%s[%u]", s->pixel ? "pc" : "vc", n);
        if (s->highest < n) s->highest = n;
        return;
    case R_ADDRESS:
        kind = s->pixel ? "oT" : "a";
        if (!s->pixel) s->address = 1;
        break;
    case R_OUTPUT: kind = "o"; break;
    case R_INT:
        if (n < 16 && s->has_int >> n & 1) snprintf(o->name, sizeof(o->name), "%d", s->defined_int[n][0]);
        else if (s->pixel) strcpy(o->name, "0");
        else kind = "i", s->ints |= 1u << (n & 31);
        o->scalar = 1;
        break;
    case R_BOOL:
        if (n < 16 && s->has_bool >> n & 1) strcpy(o->name, s->defined_bool >> n & 1 ? "true" : "false");
        else if (s->pixel) strcpy(o->name, "false");
        else kind = "b", s->bools |= 1u << (n & 31);
        o->scalar = 1;
        break;
    case R_COLOR: snprintf(o->name, sizeof(o->name), "gl_FragData[%u]", n); break;
    case R_DEPTH:
        strcpy(o->name, "gl_FragDepth");
        o->scalar = 1;
        o->mask = 1;
        break;
    case R_SAMPLER: kind = "sampler"; break;
    case R_LOOP:
        for (int k = s->depth; k-- && !*o->name;)
            if (s->loop[k]) snprintf(o->name, sizeof(o->name), "aL%d", k);
        o->scalar = 1;
        break;
    case R_MISC:
        strcpy(o->name, n ? "vFace" : "vPos");
        if (n) s->face = 1;
        else s->place = 1;
        break;
    case R_PREDICATE:
        kind = "p";
        s->predicates |= 1u << (n & 31);
        break;
    default: fail(s, "register kind", o->type); break;
    }
    if (relative) fail(s, "an index for register kind", o->type);
    if (kind) snprintf(o->name, sizeof(o->name), "%s%u", kind, n);
}

/* Model 2 has a register for each thing a vertex shader gives, model 3 numbers them and declares what they are. */
static void old_output(struct shader *s, struct operand *o)
{
    static const uint8_t uses[] = {USE_POSITION, USE_FOG, USE_PSIZE};
    struct port port = {USE_TEXCOORD, o->number, 8 + (o->number & 7), ALL};
    if (o->type == R_RASTER) port = (struct port){uses[o->number % 3], 0, o->number % 3, ALL};
    else if (o->type == R_OLD_COLOR) port = (struct port){USE_COLOR, o->number & 1, 4 + (o->number & 1), ALL};
    unsigned k = 0;
    while (k < s->outs && s->out[k].number != port.number) ++k;
    if (k == REGISTERS) fail(s, "outputs, more than", REGISTERS);
    else if (k == s->outs) s->out[s->outs++] = port;
    o->type = R_OUTPUT;
    o->number = port.number;
}

static const uint32_t *operand(struct shader *s, const uint32_t *at, struct operand *o, int destination)
{
    uint32_t token = *at++, n = token & 0x7ff;
    struct piece relative = {""};
    *o = (struct operand){.type = (uint8_t)((token >> 28 & 7) | (token >> 8 & 0x18)), .mask = ALL};
    if (n >= (o->type == R_CONST ? CONSTANTS : REGISTERS)) fail(s, "register", n);
    else o->number = (uint8_t)n;
    if (destination) {
        o->mask = token >> 16 & ALL;
        o->saturate = token >> 20 & 1;
    } else {
        o->modifier = token >> 24 & 15;
        if (o->modifier > MOD_NEG && o->modifier < MOD_ABS) fail(s, "modifier", o->modifier);
    }
    if (destination && !s->pixel && s->major < 3 && o->type >= R_RASTER && o->type <= R_OUTPUT) old_output(s, o);
    for (unsigned k = 0; k < 4; ++k) o->part[k] = destination ? (uint8_t)k : token >> (16 + 2 * k) & 3;
    if (token & RELATIVE && *at & RELATIVE) {
        fail(s, "an index for an index of register kind", o->type);
    } else if (token & RELATIVE) {
        struct operand index;
        at = operand(s, at, &index, 0);
        relative = pick(&index, 1);
    }
    name_register(s, o, token & RELATIVE ? relative.s : NULL);
    return at;
}

static __attribute__((format(printf, 2, 3))) void line(struct shader *s, const char *format, ...)
{
    struct piece r;
    va_list list;
    va_start(list, format);
    vsnprintf(r.s, sizeof(r.s), format, list);
    va_end(list);
    add(&s->body, "%s\n", r.s);
}

static void result(struct shader *s, const struct operand *to, const struct operand *when, struct piece value)
{
    unsigned n = width(to->mask);
    struct piece v = to->saturate ? text("clamp(%s, 0.0, 1.0)", value.s) : value;
    if (!when) {
        line(s, "%s%s = %s;", to->name, to->scalar ? "" : parts(to->mask).s, v.s);
        return;
    }
    line(s, "{");
    line(s, n > 1 ? "vec%2$u t = %1$s;" : "float t = %1$s;", v.s, n);
    for (unsigned k = 0, part = 0; k < 4; ++k) {
        if (!(to->mask >> k & 1)) continue;
        struct piece from = n > 1 ? text("t.%c", "xyzw"[part++]) : text("t");
        line(s, "if (%s) %s%s = %s;", pick(when, 1u << k).s, to->name, to->scalar ? "" : parts(1u << k).s, from.s);
    }
    line(s, "}");
}

static struct piece choice(const struct operand *o, unsigned mask)
{
    struct piece r = {""};
    for (unsigned k = 0; k < 4; ++k) {
        if (!(mask >> k & 1)) continue;
        struct piece one = text("%s(%s >= 0.0 ? %s : %s)", *r.s ? ", " : "", pick(o, 1u << k).s, pick(o + 1, 1u << k).s, pick(o + 2, 1u << k).s);
        strlcat(r.s, one.s, sizeof(r.s));
    }
    return broadcast(r, width(mask));
}

static struct piece product(struct shader *s, const struct operand *o, unsigned mask, unsigned columns)
{
    struct piece r = {""};
    for (unsigned k = 0; k < 4; ++k) {
        if (!(mask >> k & 1)) continue;
        struct operand row = o[1];
        row.number += k;
        name_register(s, &row, NULL);
        struct piece one = text("%sdot(%s, %s)", *r.s ? ", " : "", pick(o, columns).s, pick(&row, columns).s);
        strlcat(r.s, one.s, sizeof(r.s));
    }
    return broadcast(r, width(mask));
}

static const char *const comparison[] = {"", ">", "==", ">=", "<", "!=", "<=", ""};
static const char *const comparison_of_vectors[] = {"", "greaterThan", "equal", "greaterThanEqual", "lessThan", "notEqual", "lessThanEqual", ""};

static struct piece compared(const struct operand *o, unsigned how, unsigned mask)
{
    if (width(mask) == 1) return text("%s %s %s", pick(o, mask).s, comparison[how], pick(o + 1, mask).s);
    return text("%s(%s, %s)", comparison_of_vectors[how], pick(o, mask).s, pick(o + 1, mask).s);
}

static struct piece looked_up(struct shader *s, uint32_t token, const struct operand *o, unsigned mask)
{
    enum { PROJECTED = 1, BIASED = 2 };
    unsigned op = token & 0xffff, how = op == OP_TEX ? token >> 16 & 3 : 0, n = o[1].number & 15, kind = s->sampler[n];
    int shadow = kind == SAMPLER_2D && s->shadow >> n & 1;
    unsigned wide = kind == SAMPLER_2D && !shadow ? 3 : 7;
    struct piece at = pick(o, wide), last = pick(o, 8), more = {""};
    const char *suffix = "", *function = shadow ? "shadow2D" : kind == SAMPLER_2D ? "texture2D" : kind == SAMPLER_3D ? "texture3D" : "textureCube";
    if (how == PROJECTED) at = text("%s / %s", at.s, last.s);
    if (how == BIASED) more = text(", %s", last.s);
    if (op == OP_TEXLDL) {
        suffix = "Lod";
        more = text(", %s", last.s);
    } else if (op == OP_TEXLDD) {
        unsigned slope = kind == SAMPLER_2D ? 3 : 7;
        suffix = "GradARB";
        more = text(", %s, %s", pick(o + 2, slope).s, pick(o + 3, slope).s);
    }
    if (*suffix) s->lod = 1;
    if (kind < SAMPLER_2D || kind > SAMPLER_3D) fail(s, "a texture without a declaration, number", n);
    struct operand from = o[1];
    snprintf(from.name, sizeof(from.name), "%s", "");
    return text("%s%s(%s, %s%s)%s", function, suffix, o[1].name, at.s, more.s, pick(&from, mask).s);
}

static int value_of(struct shader *s, uint32_t token, const struct operand *to, const struct operand *o, struct piece *v)
{
    unsigned m = to->mask, n = width(m), op = token & 0xffff;
    struct piece a = pick(o, m), b = pick(o + 1, m), x = pick(o, 1);
    switch (op) {
    case OP_MOV: *v = a; break;
    case OP_ADD: *v = text("%s + %s", a.s, b.s); break;
    case OP_SUB: *v = text("%s - %s", a.s, b.s); break;
    case OP_MUL: *v = text("%s * %s", a.s, b.s); break;
    case OP_MAD: *v = text("%s * %s + %s", a.s, b.s, pick(o + 2, m).s); break;
    case OP_LRP: *v = text("%1$s * (%2$s - %3$s) + %3$s", a.s, b.s, pick(o + 2, m).s); break;
    case OP_RCP: *v = broadcast(text("(%1$s == 0.0 ? 3.4028235e38 : 1.0 / %1$s)", x.s), n); break;
    case OP_RSQ: *v = broadcast(text("(%1$s == 0.0 ? 3.4028235e38 : inversesqrt(abs(%1$s)))", x.s), n); break;
    case OP_LOG:
    case OP_LOGP: *v = broadcast(text("(%1$s == 0.0 ? -3.4028235e38 : log2(abs(%1$s)))", x.s), n); break;
    case OP_EXP:
    case OP_EXPP: *v = broadcast(text("exp2(%s)", x.s), n); break;
    case OP_POW: *v = broadcast(text("pow(abs(%s), %s)", x.s, pick(o + 1, 1).s), n); break;
    case OP_DP2ADD: *v = broadcast(text("(dot(%s, %s) + %s)", pick(o, 3).s, pick(o + 1, 3).s, pick(o + 2, 1).s), n); break;
    case OP_DP3: *v = broadcast(text("dot(%s, %s)", pick(o, 7).s, pick(o + 1, 7).s), n); break;
    case OP_DP4: *v = broadcast(text("dot(%s, %s)", pick(o, ALL).s, pick(o + 1, ALL).s), n); break;
    case OP_M4X4:
    case OP_M4X3: *v = product(s, o, m, ALL); break;
    case OP_M3X4:
    case OP_M3X3:
    case OP_M3X2: *v = product(s, o, m, 7); break;
    case OP_MIN: *v = text("min(%s, %s)", a.s, b.s); break;
    case OP_MAX: *v = text("max(%s, %s)", a.s, b.s); break;
    case OP_SLT: *v = text(n > 1 ? "vec%2$u(%1$s)" : "float(%1$s)", compared(o, 4, m).s, n); break;
    case OP_SGE: *v = text(n > 1 ? "vec%2$u(%1$s)" : "float(%1$s)", compared(o, 3, m).s, n); break;
    case OP_FRC: *v = text("fract(%s)", a.s); break;
    case OP_ABS: *v = text("abs(%s)", a.s); break;
    case OP_SGN: *v = text("sign(%s)", a.s); break;
    case OP_DSX: *v = text("dFdx(%s)", a.s); break;
    case OP_DSY: *v = text("dFdy(%s)", a.s); break;
    case OP_CRS: *v = text("cross(%s, %s)%s", pick(o, 7).s, pick(o + 1, 7).s, m == 7 ? "" : parts(m).s); break;
    case OP_NRM: *v = text("%1$s * inversesqrt(max(dot(%2$s, %2$s), 1e-37))", a.s, pick(o, 7).s); break;
    case OP_LIT:
        *v = text("vec4(1.0, max(%1$s, 0.0), %1$s > 0.0 && %2$s > 0.0 ? pow(%2$s, clamp(%3$s, -127.9961, 127.9961)) : 0.0, 1.0)%4$s", x.s, pick(o, 2).s,
                  pick(o, 8).s, parts(m).s);
        break;
    case OP_DST:
        *v = text("vec4(1.0, %s * %s, %s, %s)%s", pick(o, 2).s, pick(o + 1, 2).s, pick(o, 4).s, pick(o + 1, 8).s, parts(m).s);
        break;
    case OP_SINCOS:
        *v = (m & 3) == 3 ? text("vec2(cos(%1$s), sin(%1$s))", x.s) : text("%s(%s)", m & 1 ? "cos" : "sin", x.s);
        break;
    case OP_CMP: *v = choice(o, m); break;
    case OP_TEX:
    case OP_TEXLDL:
    case OP_TEXLDD: *v = looked_up(s, token, o, m); break;
    default: return 0;
    }
    return 1;
}

static void begin_loop(struct shader *s, int counts)
{
    if (s->depth == DEEPEST) fail(s, "loops in loops, number", DEEPEST);
    else s->loop[s->depth++] = (uint8_t)counts;
}

static void end_loop(struct shader *s)
{
    if (!s->depth) return;
    --s->depth;
    line(s, s->loop[s->depth] ? "aL%1$d += sL%1$d;\n}\n}" : "}", s->depth);
}

/* A subroutine is written where it's called. They come after the main part, each from its label to a return. */
static void call(struct shader *s, uint32_t label)
{
    const uint32_t *code = s->code;
    if (s->calls == MOST_CALLS || s->body.length > LARGEST) {
        fail(s, "calls in calls, number", (uint32_t)s->calls);
        return;
    }
    while ((*code & 0xffff) != OP_END) {
        uint32_t token = *code++;
        if ((token & 0xffff) == OP_LABEL && (*code & 0x7ff) == (label & 0x7ff)) {
            ++s->calls;
            block(s, code + 1);
            --s->calls;
            return;
        }
        code += (token & 0xffff) == OP_COMMENT ? token >> 16 & 0x7fff : token >> 24 & 15;
    }
    fail(s, "a call without its label, number", label & 0x7ff);
}

/* instructions without a destination, or with one that isn't a vector of numbers */
static int flow(struct shader *s, uint32_t token, const uint32_t *at)
{
    struct operand o[2];
    unsigned op = token & 0xffff, how = token >> 16 & 7, count = op == OP_IFC || op == OP_BREAKC || op == OP_LOOP ? 2 : op == OP_IF || op == OP_BREAKP || op == OP_REP;
    for (unsigned k = 0; k < count; ++k) {
        if (op == OP_LOOP && !k) ++at;
        else at = operand(s, at, &o[k], 0);
    }
    if (op == OP_IFC || op == OP_BREAKC)
        if (!*comparison[how]) fail(s, "comparison", how);
    switch (op) {
    case OP_IF:
        line(s, "if (%s) {", pick(o, 1).s);
        ++s->branches;
        break;
    case OP_IFC:
        line(s, "if (%s) {", compared(o, how, 1).s);
        ++s->branches;
        break;
    case OP_ELSE: line(s, "} else {"); break;
    case OP_ENDIF:
        line(s, "}");
        --s->branches;
        break;
    case OP_BREAK: line(s, "break;"); break;
    case OP_BREAKC: line(s, "if (%s) break;", compared(o, how, 1).s); break;
    case OP_BREAKP: line(s, "if (%s) break;", pick(o, 1).s); break;
    case OP_REP:
        line(s, "for (int k%1$d = 0; k%1$d < %2$s; ++k%1$d) {", s->depth, o[0].name);
        begin_loop(s, 0);
        break;
    case OP_LOOP: {
        const int32_t *known = o[1].number < 16 && s->has_int >> o[1].number & 1 ? s->defined_int[o[1].number] : NULL;
        line(s, "{\nint aL%1$d = %2$d, sL%1$d = %3$d;", s->depth, known ? known[1] : 0, known ? known[2] : 1);
        line(s, "for (int k%1$d = 0; k%1$d < %2$s; ++k%1$d) {", s->depth, o[1].name);
        begin_loop(s, 1);
        break;
    }
    case OP_ENDREP:
    case OP_ENDLOOP: end_loop(s); break;
    case OP_CALL: call(s, *at); break;
    case OP_CALLNZ:
        operand(s, at + 1, o, 0);
        line(s, "if (%s) {", pick(o, 1).s);
        call(s, *at);
        line(s, "}");
        break;
    default: return 0;
    }
    return 1;
}

static void declare(struct shader *s, const uint32_t *at)
{
    struct operand o;
    uint32_t what = *at;
    operand(s, at + 1, &o, 1);
    if (o.type == R_SAMPLER) {
        unsigned kind = what >> 27 & 15;
        s->sampler[o.number & 15] = kind == SAMPLER_CUBE || kind == SAMPLER_3D ? (uint8_t)kind : SAMPLER_2D;
        return;
    }
    int out = o.type == R_OUTPUT;
    unsigned *count = out ? &s->outs : &s->ins;
    if (o.type == R_MISC || (s->pixel && s->major < 3 && o.type == R_INPUT)) return;
    if (*count == REGISTERS || o.number >= REGISTERS) {
        fail(s, *count == REGISTERS ? "declarations, more than" : "a declaration of a register from", REGISTERS);
        return;
    }
    struct port *port = &(out ? s->out : s->in)[(*count)++];
    if (s->major < 3 && s->pixel) *port = (struct port){USE_TEXCOORD, o.number, o.number, o.mask};
    else *port = (struct port){what & 31, what >> 16 & 15, o.number, o.mask};
}

static void instruction(struct shader *s, uint32_t token, const uint32_t *at, const uint32_t *end)
{
    unsigned op = token & 0xffff, n = *at & 15, count = 0;
    struct operand to, when, from[4];
    struct piece v;
    memset(from, 0, sizeof(from));
    if (op == OP_NOP) return;
    if (op == OP_DCL) {
        declare(s, at);
        return;
    }
    if (op == OP_DEF) {
        n = *at & 255;
        s->defined[n / 8] |= (uint8_t)(1 << n % 8);
        line(s, "vec4 d%u = vec4(%s, %s, %s, %s);", n, number(at[1]).s, number(at[2]).s, number(at[3]).s, number(at[4]).s);
        return;
    }
    if (op == OP_DEFI) {
        memcpy(s->defined_int[n], at + 1, sizeof(s->defined_int[n]));
        s->has_int |= 1u << n;
        return;
    }
    if (op == OP_DEFB) {
        s->has_bool |= 1u << n;
        if (at[1]) s->defined_bool |= 1u << n;
        return;
    }
    if (flow(s, token, at)) return;
    at = operand(s, at, &to, 1);
    if (token & PREDICATED) at = operand(s, at, &when, 0);
    while (at < end && count < 4) at = operand(s, at, &from[count++], 0);
    unsigned m = to.mask;
    if (!m) return;
    if (token & PREDICATED && (op == OP_TEXKILL || op == OP_MOVA || op == OP_SETP)) {
        fail(s, "a predicate at instruction", op);
    } else if (op == OP_TEXKILL) {
        line(s, width(m) > 1 ? "if (any(lessThan(%s%s, vec%u(0.0)))) discard;" : "if (%s%s < 0.0) discard;", to.name, parts(m).s, width(m));
    } else if (op == OP_MOVA) {
        line(s, width(m) > 1 ? "%1$s%2$s = ivec%4$u(floor(%3$s + 0.5));" : "%1$s%2$s = int(floor(%3$s + 0.5));", to.name, parts(m).s, pick(from, m).s, width(m));
    } else if (op == OP_SETP && !*comparison[token >> 16 & 7]) {
        fail(s, "comparison", token >> 16 & 7);
    } else if (op == OP_SETP) {
        line(s, "%s%s = %s;", to.name, parts(m).s, compared(from, token >> 16 & 7, m).s);
    } else if (value_of(s, token, &to, from, &v)) {
        result(s, &to, token & PREDICATED ? &when : NULL, v);
    } else {
        fail(s, "instruction", op);
    }
}

static struct piece between(const struct shader *s, const struct port *p)
{
    switch (p->use) {
    case USE_TEXCOORD: return text("oT%u", p->index);
    case USE_COLOR:
        if (p->index > 1) break;
        if (s->pixel) return text(p->index ? "gl_SecondaryColor" : "gl_Color");
        return text(p->index ? "gl_FrontSecondaryColor" : "gl_FrontColor");
    case USE_FOG: return text("gl_FogFragCoord");
    case USE_PSIZE: return text("gl_PointSize");
    default: break;
    }
    return text("oS%u_%u", p->use, p->index);
}

static void header(struct shader *s, struct text *t)
{
    const struct port *ports = s->pixel ? s->in : s->out;
    unsigned count = s->pixel ? s->ins : s->outs, used = 0;
    add(t, "#version 120\n%s", s->lod ? "#extension GL_ARB_shader_texture_lod : enable\n" : "");
    if (!s->pixel) {
        add(t, "//ATTRIBMAP");
        for (unsigned v = 0; v < 16; ++v) {
            unsigned k = 0;
            while (k < s->ins && s->in[k].number != v) ++k;
            if (k < s->ins) add(t, "-%02x", s->in[k].use << 4 | s->in[k].index);
            else add(t, "-xx");
        }
        add(t, "\n");
        for (unsigned k = 0; k < s->ins; ++k) add(t, "attribute vec4 v%u;\n", s->in[k].number);
    }
    for (unsigned k = 0; k < 16; ++k)
        if (s->sampler[k]) used |= 1u << k;
    add(t, "//SAMPLERMASK-%x\n//HIGHWATER-%u\n\nuniform vec4 %s[%u];\n", used, s->highest, s->pixel ? "pc" : "vc", s->highest + 1);
    for (unsigned k = 0; k < 16; ++k) {
        static const char *const kinds[] = {"2D", "Cube", "3D"};
        unsigned kind = s->sampler[k] - SAMPLER_2D;
        if (s->sampler[k] && kind < 3) add(t, "uniform sampler%s sampler%u;\n", !kind && s->shadow >> k & 1 ? "2DShadow" : kinds[kind], k);
    }
    for (unsigned k = 0; k < 32; ++k) {
        if (s->ints >> k & 1) add(t, "uniform int i%u;\n", k);
        if (s->bools >> k & 1) add(t, "uniform bool b%u;\n", k);
    }
    const int all = s->failed && !s->pixel; /* whatever the pixel shader reads has to be there */
    for (unsigned k = 0; all && k < 10; ++k) add(t, "varying vec4 oT%u;\n", k);
    for (unsigned k = 0; !all && k < count; ++k) {
        struct piece name = between(s, &ports[k]);
        unsigned earlier = 0;
        while (earlier < k && (ports[earlier].use != ports[k].use || ports[earlier].index != ports[k].index)) ++earlier;
        if (name.s[0] != 'o' || earlier < k || (!s->pixel && ports[k].use == USE_POSITION && !ports[k].index)) continue;
        int centroid = ports[k].use == USE_TEXCOORD && s->centroid >> ports[k].index & 1;
        add(t, "%svarying vec4 %s;\n", centroid ? "centroid " : "", name.s);
    }
    add(t, "\nvoid main()\n{\n");
    for (unsigned k = 0; k < 32; ++k) {
        if (s->temps >> k & 1) add(t, "vec4 r%u = vec4(0.0);\n", k);
        if (s->predicates >> k & 1) add(t, "bvec4 p%u = bvec4(false);\n", k);
    }
    if (s->address) add(t, "ivec4 a0 = ivec4(0);\n");
    if (s->place) add(t, "vec4 vPos = vec4(gl_FragCoord.xy - 0.5, 0.0, 1.0);\n");
    if (s->face) add(t, "vec4 vFace = vec4(gl_FrontFacing ? 1.0 : -1.0);\n");
}

static void registers(struct shader *s, struct text *t)
{
    const struct port *ports = s->pixel ? s->in : s->out;
    unsigned count = s->pixel ? s->ins : s->outs, declared = 0;
    if (s->pixel && s->major < 3) return;
    for (unsigned k = 0; k < count; ++k) {
        if (!(declared >> (ports[k].number & 31) & 1)) add(t, "vec4 %c%u = vec4(0.0);\n", s->pixel ? 'v' : 'o', ports[k].number);
        declared |= 1u << (ports[k].number & 31);
        if (!s->pixel) continue;
        struct piece name = between(s, &ports[k]);
        if (ports[k].use == USE_FOG) add(t, "v%u.x = %s;\n", ports[k].number, name.s);
        else if (ports[k].use != USE_PSIZE) add(t, "v%1$u%2$s = %3$s%2$s;\n", ports[k].number, parts(ports[k].mask).s, name.s);
    }
}

static void outputs(struct shader *s, struct text *t, uint32_t options)
{
    if (s->pixel) return;
    add(t, "vec4 vTempPos = vec4(0.0);\n");
    for (unsigned k = 0; k < s->outs; ++k) {
        const struct port *p = &s->out[k];
        struct piece name = between(s, p);
        if (p->use == USE_POSITION && !p->index) add(t, "vTempPos = o%u;\n", p->number);
        else add(t, "%s = o%u%s;\n", name.s, p->number, p->use == USE_FOG || p->use == USE_PSIZE ? ".x" : "");
    }
    if (options & CLIP_PLANES) add(t, "gl_ClipVertex = vTempPos;\n");
    if (options & FIX_Z) add(t, "vTempPos.z = vTempPos.z * 2.0 - vTempPos.w;\n");
    if (options & FIX_Y) add(t, "vTempPos.y = -vTempPos.y;\n");
    add(t, "gl_Position = vTempPos;\n");
}

static int known_version(uint32_t version)
{
    return (version >> 16 == PIXEL || version >> 16 == VERTEX) && (version >> 8 & 255) >= 1 && (version >> 8 & 255) <= 3;
}

/* A shader of Direct3D 11 doesn't say so here, but the library moves only what a vertex shader gives. */
static int is_vertex(uint32_t version, uint32_t options)
{
    return known_version(version) ? version >> 16 == VERTEX : (options & FIX_Y) != 0;
}

static int library_can(const uint32_t *code)
{
    uint32_t version = *code++;
    if (!known_version(version) || (version >> 8 & 255) == 3) return 0;
    if ((version >> 8 & 255) < 2) return 1;
    const int vertex = version >> 16 == VERTEX;
    for (uint32_t token; (token = *code++), (token & 0xffff) != OP_END;) {
        uint32_t op = token & 0xffff;
        if (op == OP_COMMENT) {
            code += token >> 16 & 0x7fff;
            continue;
        }
        if (vertex) {
            if (token >> 24 & 15 && (*code & 0x700018ff) == POINT_SIZE) return 0;
        } else if (token & PREDICATED || (op >= OP_CALL && op <= OP_LABEL) || op == OP_IFC || op == OP_BREAK || op == OP_BREAKC ||
                   (op >= OP_DSX && op <= OP_BREAKP)) {
            return 0;
        }
        code += token >> 24 & 15;
    }
    return 1;
}

static void block(struct shader *s, const uint32_t *code)
{
    const int branches = s->branches, depth = s->depth;
    while (!s->failed && (*code & 0xffff) != OP_END) {
        uint32_t token = *code++;
        if ((token & 0xffff) == OP_COMMENT) {
            code += token >> 16 & 0x7fff;
            continue;
        }
        if ((token & 0xffff) == OP_RET) {
            if (s->branches != branches || s->depth != depth) fail(s, "a return inside a branch or loop, instruction", OP_RET);
            return;
        }
        const uint32_t *end = code + (token >> 24 & 15);
        instruction(s, token, code, end);
        code = end;
    }
}

static void translate(struct text *t, const uint32_t *code, uint32_t options, uint32_t shadow, uint32_t centroid)
{
    uint32_t version = *code++;
    struct shader *s = calloc(1, sizeof(*s));
    if (!s) return;
    s->pixel = !is_vertex(version, options);
    s->major = (int)(version >> 8 & 255);
    s->shadow = s->pixel && shadow != 0xffffffff ? shadow : 0;
    s->centroid = centroid;
    if (!known_version(version)) fail(s, version == DIRECT3D_11 ? "the format of Direct3D 11, number" : "version", version);
    s->code = code;
    block(s, code);
    while (s->depth) end_loop(s);
    header(s, t);
    if (!s->failed) {
        registers(s, t);
        add(t, "%s", s->body.p ? s->body.p : "");
        outputs(s, t, options);
    } else {
        add(t, s->pixel ? "discard;\n" : "gl_Position = vec4(0.0);\n");
        for (unsigned k = 0; !s->pixel && k < 10; ++k) add(t, "oT%u = vec4(0.0);\n", k);
    }
    add(t, "}\n");
    free(s->body.p);
    free(s);
}

BRIDGE(b_translate)
{
    const uint32_t *code = g2h(A(c, 1));
    if (library_can(code)) {
        uint32_t arguments[8];
        for (int k = 0; k < 8; ++k) arguments[k] = A(c, k);
        R32(c, (uint32_t)cpu_call(library_translation, arguments, 8));
        return;
    }
    struct text t = {0};
    uint32_t to = gr32(A(c, 2)), room = gr32(A(c, 2) + 4);
    translate(&t, code, A(c, 4), A(c, 5), A(c, 6));
    if (t.p && t.length < room) memcpy(g2h(to), t.p, t.length + 1);
    else if (room) gw8(to, 0);
    gw8(A(c, 3), (uint8_t)is_vertex(*code, A(c, 4)));
    free(t.p);
    R32(c, 0);
}

static void apply(struct gimage *image)
{
    const struct gsection *text = loader_section(image, "__TEXT", "__text");
    library_translation = loader_local_symbol(image, "__ZN7D3DToGL15TranslateShaderEPjP10CUtlBufferPbjijPc");
    if (!text || !library_translation || text->size < 5 || !gmem_is_mapped(text->addr, text->size)) return;
    if (fixes_code_hash(library_translation, LENGTH) != HASH) return;
    uint32_t stub = 0;
    for (uint32_t at = text->addr, last = at + text->size - 5; at <= last; ++at) {
        if (gr8(at) != 0xe8 || at + 5 + gr32(at + 1) != library_translation) continue;
        if (!stub) stub = bridge_callback(b_translate, "Garry's Mod fix: shader model 3");
        if (!fixes_call(at, stub)) s32_debug("game fix: Garry's Mod gets shaders of model 3 from mods");
    }
}

const struct game_fix fix_garrys_mod_shaders = {"Garry's Mod (shaders)", "libtogl.dylib", apply};
