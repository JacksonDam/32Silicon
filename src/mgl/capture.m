#include "mgl.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* A copy of a vertex function that writes its results to a buffer, four floats for each member of main0_out. */

static void add(struct mgl_capture *c, const char *name, char kind, int components, int element)
{
    c->outputs = realloc(c->outputs, sizeof(*c->outputs) * (size_t)(c->count + 1));
    struct mgl_capture_output *o = &c->outputs[c->count++];
    o->name = strdup(name);
    o->kind = kind;
    o->components = components;
    o->element = element;
}

static void members(struct mgl_capture *c, const char *body, const char *end)
{
    while (body < end) {
        const char *line = body, *stop = memchr(body, '\n', (size_t)(end - body));
        body = stop ? stop + 1 : end;
        if (!stop) stop = end;
        char type[32], name[256];
        while (line < stop && isspace((unsigned char)*line)) ++line;
        size_t n = 0;
        while (line < stop && isalnum((unsigned char)*line) && n + 1 < sizeof(type)) type[n++] = *line++;
        type[n] = 0;
        while (line < stop && isspace((unsigned char)*line)) ++line;
        n = 0;
        while (line < stop && (isalnum((unsigned char)*line) || *line == '_') && n + 1 < sizeof(name)) name[n++] = *line++;
        name[n] = 0;
        int components = isdigit((unsigned char)type[strlen(type) ? strlen(type) - 1 : 0]) ? type[strlen(type) - 1] - '0' : 1;
        char kind = !strncmp(type, "float", 5) ? 'f' : !strncmp(type, "int", 3) ? 'i' : !strncmp(type, "uint", 4) ? 'u' : 0;
        if (!kind || !n) continue;
        int count = 1;
        for (const char *p = line; p < stop; ++p)
            if (*p == '[' && isdigit((unsigned char)p[1])) count = atoi(p + 1);
        for (int k = 0; k < count; ++k) add(c, name, kind, components, count > 1 ? k : -1);
    }
}

static NSString *stores(const struct mgl_capture *c, NSString *vertex, NSString *instance)
{
    static const char *const pad[5] = {"", ", 0.0, 0.0, 0.0", ", 0.0, 0.0", ", 0.0", ""};
    NSMutableString *s = [NSMutableString stringWithFormat:@"{ device float4 *mgl_to = mgl_capture + ((%@ - mgl_first.z) * mgl_first.y + %@ - mgl_first.x) * %d; ",
                                                           instance, vertex, c->count];
    for (int k = 0; k < c->count; ++k) {
        const struct mgl_capture_output *o = &c->outputs[k];
        NSString *value = [NSString stringWithFormat:@"out.%s", o->name];
        if (o->element >= 0) value = [value stringByAppendingFormat:@"[%d]", o->element];
        if (o->kind != 'f') value = [NSString stringWithFormat:o->components > 1 ? @"as_type<float%d>(%@)" : @"as_type<float>(%2$@)", o->components, value];
        [s appendFormat:@"mgl_to[%d] = float4(%@%s); ", k, value, pad[o->components]];
    }
    [s appendString:@"return; }"];
    return s;
}

static NSString *parameter(NSString *signature, NSString *attribute)
{
    NSRange at = [signature rangeOfString:attribute];
    if (at.location == NSNotFound) return nil;
    NSString *before = [[signature substringToIndex:at.location] stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
    return [before substringFromIndex:[before rangeOfString:@" " options:NSBackwardsSearch].location + 1];
}

static NSString *capturing(struct mgl_capture *c, const char *msl)
{
    const char *body = strstr(msl, "struct main0_out\n{\n"), *end = body ? strstr(body, "\n};") : NULL;
    if (!end) return nil;
    members(c, body + strlen("struct main0_out\n{\n"), end);
    NSMutableString *s = [NSMutableString stringWithUTF8String:msl];
    NSRange start = [s rangeOfString:@"vertex main0_out main0("];
    if (start.location == NSNotFound) return nil;
    NSRange line = [s lineRangeForRange:start];
    NSString *signature = [[s substringWithRange:line] stringByTrimmingCharactersInSet:NSCharacterSet.newlineCharacterSet];
    NSString *vertex = parameter(signature, @"[[vertex_id]]"), *instance = parameter(signature, @"[[instance_id]]");
    NSMutableString *changed = [NSMutableString stringWithString:signature];
    [changed replaceOccurrencesOfString:@"vertex main0_out main0(" withString:@"vertex void main0(" options:0 range:NSMakeRange(0, changed.length)];
    NSUInteger close = changed.length - 1;
    NSMutableString *more = [NSMutableString stringWithFormat:@"%sdevice float4 *mgl_capture [[buffer(%d)]], constant uint4 &mgl_first [[buffer(%d)]]",
                                                              [changed hasSuffix:@"main0()"] ? "" : ", ", MGL_CAPTURE_BUFFER, MGL_CAPTURE_BUFFER - 1];
    if (!vertex) [more appendString:@", uint mgl_vertex [[vertex_id]]"];
    if (!instance) [more appendString:@", uint mgl_instance [[instance_id]]"];
    [changed insertString:more atIndex:close];
    [changed appendString:@"\n"];
    [s replaceCharactersInRange:line withString:changed];
    NSArray<NSString *> *lines = [s componentsSeparatedByString:@"\n"];
    NSString *store = stores(c, vertex ? vertex : @"mgl_vertex", instance ? instance : @"mgl_instance");
    NSMutableArray<NSString *> *out = [NSMutableArray array];
    for (NSString *l in lines) {
        if ([l containsString:@"Adjust clip-space for Metal"] || [l containsString:@"Invert Y-axis for Metal"]) continue;
        [out addObject:[l stringByReplacingOccurrencesOfString:@"return out;" withString:store]];
    }
    return [out componentsJoinedByString:@"\n"];
}

const struct mgl_capture *mgl_program_capture(struct mgl_ctx *ctx, struct mgl_program *p)
{
    if (p->capture) return p->capture->function ? p->capture : NULL;
    struct mgl_capture *c = p->capture = calloc(1, sizeof(*c));
    if (!p->sl.msl[MGL_VERTEX]) return NULL;
    @autoreleasepool {
        NSString *source = capturing(c, p->sl.msl[MGL_VERTEX]);
        if (source) c->function = mgl_compile_msl(ctx, source.UTF8String);
        if (!c->function) mgl_log("%s cannot return its vertices", p->title);
    }
    return c->function ? c : NULL;
}

void mgl_capture_free(struct mgl_capture *c)
{
    if (!c) return;
    for (int k = 0; k < c->count; ++k) free(c->outputs[k].name);
    free(c->outputs);
    [c->function release];
    free(c);
}

int mgl_capture_find(const struct mgl_capture *c, const char *name, int element)
{
    char flat[300];
    snprintf(flat, sizeof(flat), "%s_%d", name, element < 0 ? 0 : element);
    for (int k = 0; k < c->count; ++k) {
        const struct mgl_capture_output *o = &c->outputs[k];
        if (!strcmp(o->name, name) && (o->element < 0 ? element <= 0 : o->element == (element < 0 ? 0 : element))) return k;
        if (element >= 0 && !strcmp(o->name, flat)) return k;
    }
    return -1;
}

int mgl_program_writes_point_size(struct mgl_program *p)
{
    if (!p->writes_point_size) p->writes_point_size = p->sl.msl[MGL_VERTEX] && strstr(p->sl.msl[MGL_VERTEX], "[[point_size]]") ? 1 : -1;
    return p->writes_point_size > 0;
}

/* The program's vertex function with the point size from a buffer. */
id<MTLFunction> mgl_program_points(struct mgl_ctx *ctx, struct mgl_program *p)
{
    int form = mgl_clip_form(ctx, p);
    id<MTLFunction> *made = form ? &p->clipped[form - 1].points : &p->points;
    if (*made || !p->sl.msl[MGL_VERTEX]) return *made;
    @autoreleasepool {
        NSMutableString *s = [NSMutableString stringWithUTF8String:mgl_vertex_text(ctx, p)];
        NSRange start = [s rangeOfString:@"vertex main0_out main0("];
        if (start.location == NSNotFound) return nil;
        NSRange line = [s lineRangeForRange:start], sized = [s rangeOfString:@"[[point_size]]"];
        NSUInteger close = [s rangeOfString:@")" options:NSBackwardsSearch range:line].location;
        NSString *before = [s substringWithRange:NSMakeRange(line.location, close - line.location)], *name = @"mgl_point_size";
        if (sized.location != NSNotFound) name = parameter([s substringWithRange:[s lineRangeForRange:sized]], @"[[point_size]]");
        [s replaceOccurrencesOfString:@"return out;" withString:[NSString stringWithFormat:@"{ out.%@ = mgl_size; return out; }", name] options:0
                                range:NSMakeRange(0, s.length)];
        [s insertString:[NSString stringWithFormat:@"%sconstant float &mgl_size [[buffer(%d)]]", [before hasSuffix:@"("] ? "" : ", ", MGL_POINT_BUFFER]
                atIndex:close];
        if (sized.location == NSNotFound)
            [s replaceOccurrencesOfString:@"struct main0_out\n{\n" withString:@"struct main0_out\n{\n    float mgl_point_size [[point_size]];\n" options:0
                                    range:NSMakeRange(0, s.length)];
        *made = mgl_compile_msl(ctx, s.UTF8String);
    }
    return *made;
}

/* Whether a vertex function writes the two colours for back faces. */
void mgl_back_colors(const char *vertex, int back[2])
{
    back[0] = vertex && strstr(vertex, " mgl_BackColor [[user(");
    back[1] = vertex && strstr(vertex, " mgl_BackSecondaryColor [[user(");
}

static NSUInteger insert_member(NSMutableString *s, const char *type, NSString *member)
{
    NSString *head = [NSString stringWithFormat:@"struct %s\n{\n", type];
    NSRange at = [s rangeOfString:head];
    if (at.location != NSNotFound) [s insertString:member atIndex:NSMaxRange(at)];
    return at.location;
}

/* Names and numbers of the outputs of four floats that go to colour buffers. */
static NSArray<NSArray<NSString *> *> *color_outputs(NSString *s)
{
    NSMutableArray *found = [NSMutableArray array];
    NSRegularExpression *output = [NSRegularExpression regularExpressionWithPattern:@"float4 (\\w+) \\[\\[color\\((\\d+)\\)\\]\\];" options:0 error:NULL];
    for (NSTextCheckingResult *r in [output matchesInString:s options:0 range:NSMakeRange(0, s.length)])
        [found addObject:@[[s substringWithRange:[r rangeAtIndex:1]], [s substringWithRange:[r rangeAtIndex:2]]]];
    return found;
}

/* A fragment function that also says which samples it covers and does what the variant asks for. Coverage has four steps for each sample, by
   way of a pattern of two by two pixels; pixels and samples fill up in the order in which Metal turns alpha into coverage, so that the two
   agree. */
char *mgl_fragment_text(const char *msl, int samples, unsigned variant, const int back[2])
{
    static const char head[] = "struct mgl_covered { uint steps, invert, mask; };\n"
                               "static inline uint mgl_cover(float2 at, uint samples, constant mgl_covered &c)\n{\n"
                               "    uint x = uint(at.x) & 1u, y = uint(at.y) & 1u, step = x == y ? x : 2u + y;\n"
                               "    uint count = c.steps / 4u + (c.steps % 4u > step ? 1u : 0u);\n"
                               "    uint bits = samples == 4u ? 0xfb910u >> 4u * count & 15u : (1u << count) - 1u;\n"
                               "    return (c.invert != 0u ? ~bits : bits) & c.mask & ((1u << samples) - 1u);\n}\n\n";
    static const char *const logic[16] = {"uint4(0u)", "a & b", "a & ~b", "a", "~a & b", "b", "a ^ b", "a | b",
                                          "~(a | b)", "~(a ^ b)", "~b", "a | ~b", "~a", "~a | b", "~(a & b)", "uint4(255u)"};
    char *result = NULL;
    @autoreleasepool {
        NSString *s = @(msl);
        NSRange start = [s rangeOfString:@"fragment main0_out main0("], plain = [s rangeOfString:@"fragment void main0("];
        int empty = start.location == NSNotFound;
        NSRange names = [s rangeOfString:@"using namespace metal;\n"];
        if ((empty && plain.location == NSNotFound) || names.location == NSNotFound) return NULL;
        NSRange line = [s lineRangeForRange:empty ? plain : start];
        NSMutableString *signature = [[[s substringWithRange:line] stringByTrimmingCharactersInSet:NSCharacterSet.newlineCharacterSet] mutableCopy];
        [signature autorelease];
        NSString *position = parameter(signature, @"[[position]]");
        NSMutableString *before = [NSMutableString stringWithString:[s substringToIndex:line.location]];
        NSMutableString *body = [NSMutableString stringWithString:[s substringFromIndex:NSMaxRange(line)]];
        NSMutableArray<NSString *> *more = [NSMutableArray array];
        NSMutableString *first = [NSMutableString string], *last = [NSMutableString string];
        NSArray *colors = color_outputs(before);
        int inputs = [signature containsString:@"main0_in in [[stage_in]]"];
        if (samples) [more addObject:[NSString stringWithFormat:@"constant mgl_covered &mgl_coverage [[buffer(%d)]]", MGL_COVERAGE_BUFFER]];
        if (variant & MGL_FRAGMENT_STIPPLE) [more addObject:[NSString stringWithFormat:@"constant uint *mgl_stipple [[buffer(%d)]]", MGL_STIPPLE_BUFFER]];
        if (variant & MGL_FRAGMENT_LINE) {
            [more addObject:[NSString stringWithFormat:@"constant mgl_dash &mgl_dashes [[buffer(%d)]]", MGL_STIPPLE_BUFFER]];
            NSMutableString *fields = [NSMutableString string];
            for (NSString *f in @[@"along", @"across", @"phase"])
                [fields appendFormat:@"    float mgl_%@ [[user(mgl_%@), center_no_perspective]];\n", f, f];
            if (inputs) insert_member(before, "main0_in", fields);
            else [before appendFormat:@"struct main0_in\n{\n%@};\n", fields];
            [before insertString:@"struct mgl_dash { uint pattern; float factor; uint smooth; float half_width; };\n" atIndex:NSMaxRange(names)];
        }
        if (!position && (samples || (variant & MGL_FRAGMENT_STIPPLE))) {
            [more addObject:@"float4 mgl_at [[position]]"];
            position = @"mgl_at";
        }
        int coords = variant >> MGL_FRAGMENT_COORDS & 255;
        if (coords || (variant & (MGL_FRAGMENT_ROUND | MGL_FRAGMENT_FLIP))) {
            NSString *point = parameter(signature, @"[[point_coord]]");
            if (!point) [more addObject:@"float2 mgl_point [[point_coord]]"];
            if (point && (variant & MGL_FRAGMENT_FLIP)) {
                [signature replaceOccurrencesOfString:[point stringByAppendingString:@" [[point_coord]]"] withString:@"mgl_point [[point_coord]]" options:0
                                                range:NSMakeRange(0, signature.length)];
                [first appendFormat:@"\n    float2 %@ = float2(mgl_point.x, 1.0 - mgl_point.y);", point];
            } else if (point) {
                [first appendFormat:@"\n    float2 mgl_point = %@;", point];
            }
            for (int u = 0; u < 8; ++u)
                if ((coords & (1 << u)) && [before containsString:[NSString stringWithFormat:@"float4 mgl_TexCoord_%d [[user(", u]])
                    [first appendFormat:@"\n    in.mgl_TexCoord_%d = float4(mgl_point.x, %s, 0.0, 1.0);", u,
                                        variant & MGL_FRAGMENT_FLIP ? "mgl_point.y" : "1.0 - mgl_point.y"];
        }
        if (variant & MGL_FRAGMENT_ROUND) {
            [first appendString:@"\n    float mgl_size = 1.0 / max(abs(dfdx(mgl_point.x)), 1.0 / 512.0);"
                                @"\n    float mgl_alpha = saturate(mgl_size * 0.5 + 0.5 - length((mgl_point - 0.5) * mgl_size));"
                                @"\n    if (mgl_alpha <= 0.0) discard_fragment();"];
        }
        if ((variant & MGL_FRAGMENT_TWO_SIDE) && inputs && back) {
            static const char *const fronts[2] = {"mgl_FrontColor", "mgl_FrontSecondaryColor"};
            static const char *const backs[2] = {"mgl_BackColor", "mgl_BackSecondaryColor"};
            NSMutableString *swap = [NSMutableString string];
            for (int k = 0; k < 2; ++k) {
                if (!back[k] || ![before containsString:[NSString stringWithFormat:@"float4 %s [[user(", fronts[k]]]) continue;
                insert_member(before, "main0_in", [NSString stringWithFormat:@"    float4 mgl_back%d [[user(%s_1_0)]];\n", k, backs[k]]);
                [swap appendFormat:@" in.%s = in.mgl_back%d;", fronts[k], k];
            }
            if (swap.length) {
                NSString *facing = parameter(signature, @"[[front_facing]]");
                if (!facing) [more addObject:@"bool mgl_facing [[front_facing]]"];
                [first appendFormat:@"\n    if (!%@) {%@ }", facing ? facing : @"mgl_facing", swap];
            }
        }
        if (variant & MGL_FRAGMENT_LINE) {
            if (!inputs) [more addObject:@"main0_in in [[stage_in]]"];
            [first appendString:@"\n    if ((mgl_dashes.pattern >> (uint(max(floor((in.mgl_phase + in.mgl_along + 1.0 / 32.0) / mgl_dashes.factor), 0.0)) & 15u) & 1u) == 0u) discard_fragment();"
                                @"\n    float mgl_alpha = mgl_dashes.smooth == 0u ? 1.0 : "
                                @"saturate(min(in.mgl_across + 0.5, mgl_dashes.half_width) - max(in.mgl_across - 0.5, -mgl_dashes.half_width));"
                                @"\n    if (mgl_alpha <= 0.0) discard_fragment();"];
        }
        if (variant & MGL_FRAGMENT_FLAT) {
            NSRegularExpression *color = [NSRegularExpression regularExpressionWithPattern:@"(float4 mgl_(?:FrontColor|FrontSecondaryColor|back[01]) \\[\\[user\\(\\w+\\))\\]\\]"
                                                                                   options:0 error:NULL];
            [color replaceMatchesInString:before options:0 range:NSMakeRange(0, before.length) withTemplate:@"$1, flat]]"];
        }
        if (variant & (MGL_FRAGMENT_ROUND | MGL_FRAGMENT_LINE))
            for (NSArray *c in colors) [last appendFormat:@"out.%@.w *= mgl_alpha; ", c[0]];
        if (variant & MGL_FRAGMENT_LOGIC) {
            for (NSArray *c in colors) {
                [more addObject:[NSString stringWithFormat:@"float4 mgl_under%@ [[color(%@)]]", c[1], c[1]]];
                [last appendFormat:@"out.%@ = mgl_logic(out.%@, mgl_under%@); ", c[0], c[0], c[1]];
            }
            [before insertString:[NSString stringWithFormat:@"static inline float4 mgl_logic(float4 s, float4 d)\n{\n"
                                                            @"    uint4 a = uint4(round(saturate(s) * 255.0)), b = uint4(round(saturate(d) * 255.0));\n"
                                                            @"    return float4((%s) & 255u) / 255.0;\n}\n\n", logic[variant >> MGL_FRAGMENT_OP & 15]]
                         atIndex:NSMaxRange(names)];
        }
        if (more.count)
            [signature insertString:[NSString stringWithFormat:@"%s%@", [signature hasSuffix:@"main0()"] ? "" : ", ", [more componentsJoinedByString:@", "]]
                            atIndex:signature.length - 1];
        if (samples) {
            NSString *cover = [NSString stringWithFormat:@"mgl_cover(%@.xy, %du, mgl_coverage)", position, samples];
            if (empty) {
                [signature replaceOccurrencesOfString:@"fragment void main0(" withString:@"fragment main0_out main0(" options:0
                                                range:NSMakeRange(0, signature.length)];
                [before appendString:@"struct main0_out { uint mgl_samples [[sample_mask]]; };\n"];
                NSString *leave = [NSString stringWithFormat:@"return main0_out{ %@ };", cover];
                [body replaceOccurrencesOfString:@"return;" withString:leave options:0 range:NSMakeRange(0, body.length)];
                [body insertString:[leave stringByAppendingString:@"\n"] atIndex:[body rangeOfString:@"}" options:NSBackwardsSearch].location];
            } else {
                insert_member(before, "main0_out", @"    uint mgl_samples [[sample_mask]];\n");
                [last appendFormat:@"out.mgl_samples = %@; ", cover];
            }
            [before insertString:@(head) atIndex:NSMaxRange(names)];
        }
        if (variant & MGL_FRAGMENT_DEPTH_FREE)
            [before replaceOccurrencesOfString:@"{ return saturate(d); }" withString:@"{ return d; }" options:0 range:NSMakeRange(0, before.length)];
        if (variant & (MGL_FRAGMENT_DEPTH_ALPHA | MGL_FRAGMENT_DEPTH_INTENSITY))
            [before replaceOccurrencesOfString:@"return float4(float3(d), 1.0);"
                                    withString:variant & MGL_FRAGMENT_DEPTH_ALPHA ? @"return float4(0.0, 0.0, 0.0, d);" : @"return float4(d);"
                                       options:0
                                         range:NSMakeRange(0, before.length)];
        if (variant & MGL_FRAGMENT_STIPPLE)
            [first insertString:[NSString stringWithFormat:@"\n    if ((mgl_stipple[uint(%@.y) & 31u] >> (31u - (uint(%@.x) & 31u)) & 1u) == 0u) discard_fragment();",
                                                           position, position]
                        atIndex:0];
        if (last.length)
            [body replaceOccurrencesOfString:@"return out;" withString:[NSString stringWithFormat:@"{ %@return out; }", last] options:0
                                       range:NSMakeRange(0, body.length)];
        [body insertString:first atIndex:[body rangeOfString:@"{"].location + 1];
        result = strdup([NSString stringWithFormat:@"%@%@\n%@", before, signature, body].UTF8String);
    }
    return result;
}
