#define GL_DO_NOT_WARN_IF_MULTI_GL_VERSION_HEADERS_INCLUDED
#include "fixed.h"
#include "transfer.h"

#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { T_OFF, T_1D, T_2D, T_3D, T_CUBE, T_RECT };
enum { B_RGBA, B_RGB, B_ALPHA, B_LUM, B_LA, B_INT };
enum { E_MODULATE, E_REPLACE, E_DECAL, E_BLEND, E_ADD, E_COMBINE };
enum { G_OBJECT = 1, G_EYE, G_SPHERE, G_REFLECTION, G_NORMAL };

struct unit_key {
    uint8_t target, base, mode, gen, gen_mode[4];
    uint8_t crgb, calpha, srgb[3], salpha[3], orgb[3], oalpha[3], scale_rgb, scale_alpha;
    uint8_t coord_replace, identity, shadow;
};

struct ffp_key {
    struct unit_key unit[MGL_FFP_UNITS];
    uint8_t nunits, alpha, fog, fog_coord, lighting, lights, two_side, local_viewer, separate_specular, normalize;
    uint8_t color_material, cm_face, flat, color_sum, clip, point_sprite, point_atten, outputs, point_size;
    uint8_t blend, blend_unity;
    uint8_t partner, varyings, coords;
};

struct mgl_ffp_entry {
    struct ffp_key key;
    struct mgl_program *program;
    int texgen, atten;
};

static uint8_t base_of(GLenum internal)
{
    switch (mgl_base_format(internal)) {
    case GL_ALPHA: return B_ALPHA;
    case GL_LUMINANCE: case GL_DEPTH_COMPONENT: return B_LUM;
    case GL_LUMINANCE_ALPHA: return B_LA;
    case GL_INTENSITY: return B_INT;
    case GL_RGB: case GL_RED: case GL_RG: return B_RGB;
    default: return B_RGBA;
    }
}

static uint8_t env_mode(GLenum mode)
{
    switch (mode) {
    case GL_REPLACE: return E_REPLACE;
    case GL_DECAL: return E_DECAL;
    case GL_BLEND: return E_BLEND;
    case GL_ADD: return E_ADD;
    case GL_COMBINE: return E_COMBINE;
    default: return E_MODULATE;
    }
}

static uint8_t combine_code(GLenum f)
{
    switch (f) {
    case GL_REPLACE: return 0;
    case GL_ADD: return 2;
    case GL_ADD_SIGNED: return 3;
    case GL_INTERPOLATE: return 4;
    case GL_SUBTRACT: return 5;
    case GL_DOT3_RGB: case 0x8740: return 6;
    case GL_DOT3_RGBA: case 0x8741: return 7;
    default: return 1;
    }
}

static uint8_t source_code(GLenum s)
{
    if (s >= GL_TEXTURE0 && s < GL_TEXTURE0 + MGL_FFP_UNITS) return (uint8_t)(8 + s - GL_TEXTURE0);
    switch (s) {
    case GL_CONSTANT: return 1;
    case GL_PRIMARY_COLOR: return 2;
    case GL_PREVIOUS: return 3;
    case GL_ZERO: return 4;
    case GL_ONE: return 5;
    default: return 0;
    }
}

static uint8_t operand_code(GLenum o)
{
    switch (o) {
    case GL_ONE_MINUS_SRC_COLOR: return 1;
    case GL_SRC_ALPHA: return 2;
    case GL_ONE_MINUS_SRC_ALPHA: return 3;
    default: return 0;
    }
}

static uint8_t gen_code(GLenum mode)
{
    switch (mode) {
    case GL_OBJECT_LINEAR: return G_OBJECT;
    case GL_SPHERE_MAP: return G_SPHERE;
    case GL_REFLECTION_MAP: return G_REFLECTION;
    case GL_NORMAL_MAP: return G_NORMAL;
    default: return G_EYE;
    }
}

static int draw_outputs(struct mgl_ctx *ctx)
{
    struct mgl_framebuffer *fb = ctx->draw_fb;
    if (!fb->name) return 1;
    int n = 1;
    for (int k = 0; k < MGL_DRAW_BUFFERS; ++k)
        if (fb->draw_buffers[k] != GL_NONE) n = k + 1;
    return n;
}

static int texture_usable(struct mgl_texture *t)
{
    if (!t || t->format == MTLPixelFormatInvalid) return 0;
    int base = t->base_level < 0 ? 0 : t->base_level > 15 ? 15 : t->base_level;
    return t->levels[base].defined;
}

static void build_key(struct mgl_ctx *ctx, struct ffp_key *k)
{
    struct mgl_ffp *f = ctx->ffp;
    struct mgl_fixed_state *s = &f->s;
    memset(k, 0, sizeof(*k));
    for (int u = 0; u < MGL_FFP_UNITS; ++u) {
        unsigned e = s->tex_enabled[u];
        if (!e) continue;
        struct mgl_texture *t;
        uint8_t target;
        if (e & MGL_TEX_CUBE) t = ctx->units[u][3], target = T_CUBE;
        else if (e & MGL_TEX_3D) t = ctx->units[u][2], target = T_3D;
        else if (e & MGL_TEX_RECT) t = ctx->units[u][4], target = T_RECT;
        else if (e & MGL_TEX_2D) t = ctx->units[u][1], target = T_2D;
        else t = ctx->units[u][0], target = T_1D;
        if (!texture_usable(t)) continue;
        struct unit_key *uk = &k->unit[u];
        const struct mgl_texenv *env = &s->env[u];
        uk->target = target;
        uk->base = base_of(t->internal);
        if (mgl_format_is_depth(t->format)) {
            const struct mgl_sampler_params *p = ctx->unit_samplers[u] ? &ctx->unit_samplers[u]->params : &t->sampler;
            uk->base = t->depth_mode == GL_ALPHA ? B_ALPHA : t->depth_mode == GL_INTENSITY ? B_INT : B_LUM;
            uk->shadow = p->compare_mode == GL_COMPARE_R_TO_TEXTURE && target != T_3D && target != T_CUBE;
        }
        uk->mode = env_mode(env->mode);
        uk->identity = (f->texture_identity >> u) & 1;
        uk->gen = (uint8_t)(s->gen_enabled[u] & 15);
        for (int c = 0; c < 4; ++c)
            if (uk->gen & (1u << c)) uk->gen_mode[c] = gen_code(s->gen[u][c].mode);
        if (uk->mode == E_COMBINE) {
            uk->crgb = combine_code(env->combine_rgb);
            uk->calpha = combine_code(env->combine_alpha);
            for (int a = 0; a < 3; ++a) {
                uk->srgb[a] = source_code(env->src_rgb[a]);
                uk->salpha[a] = source_code(env->src_alpha[a]);
                uk->orgb[a] = operand_code(env->op_rgb[a]);
                uk->oalpha[a] = operand_code(env->op_alpha[a]);
            }
            uk->scale_rgb = (uint8_t)(env->scale_rgb >= 3 ? 4 : env->scale_rgb >= 1.5f ? 2 : 1);
            uk->scale_alpha = (uint8_t)(env->scale_alpha >= 3 ? 4 : env->scale_alpha >= 1.5f ? 2 : 1);
        }
        uk->coord_replace = (uint8_t)(s->point_sprite && env->coord_replace);
        k->nunits = (uint8_t)(u + 1);
    }
    if (s->alpha_test && s->alpha_func != GL_ALWAYS) k->alpha = (uint8_t)(s->alpha_func - GL_NEVER + 1);
    if (s->fog) {
        k->fog = s->fog_mode == GL_LINEAR ? 1 : s->fog_mode == GL_EXP2 ? 3 : 2;
        k->fog_coord = s->fog_source == GL_FOG_COORD;
    }
    if (s->lighting) {
        k->lighting = 1;
        k->lights = (uint8_t)s->lights;
        k->two_side = (uint8_t)s->two_side;
        k->local_viewer = (uint8_t)s->local_viewer;
        k->separate_specular = s->color_control == GL_SEPARATE_SPECULAR_COLOR;
        k->normalize = (uint8_t)(s->normalize ? 1 : s->rescale_normal ? 2 : 0);
        if (s->color_material) {
            switch (s->cm_mode) {
            case GL_AMBIENT: k->color_material = 1; break;
            case GL_DIFFUSE: k->color_material = 2; break;
            case GL_SPECULAR: k->color_material = 3; break;
            case GL_EMISSION: k->color_material = 4; break;
            default: k->color_material = 5; break;
            }
            k->cm_face = s->cm_face == GL_FRONT ? 1 : s->cm_face == GL_BACK ? 2 : 3;
        }
    }
    k->flat = s->shade_model == GL_FLAT;
    k->color_sum = (uint8_t)(s->color_sum && !s->lighting);
    k->clip = (uint8_t)s->clip_enabled;
    k->point_sprite = (uint8_t)s->point_sprite;
    k->point_atten = s->point_atten[0] != 1 || s->point_atten[1] != 0 || s->point_atten[2] != 0;
    k->outputs = (uint8_t)draw_outputs(ctx);
    k->point_size = (uint8_t)f->vertex_point_size;
    if (s->vertex_blend) {
        const struct mgl_attrib *a = mgl_vao_kept(ctx->vao, MGL_ATTRIB_WEIGHT, 1);
        k->blend = (uint8_t)s->vertex_units;
        k->blend_unity = (uint8_t)(s->weight_unity ? 1 : a->enabled && a->size < 4 && s->vertex_units == 4 ? 2 : 0);
    }
}

/* text */

struct text {
    char *s;
    size_t n, cap;
};

static void put(struct text *t, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void put(struct text *t, const char *format, ...)
{
    va_list ap;
    for (;;) {
        va_start(ap, format);
        int n = vsnprintf(t->s ? t->s + t->n : NULL, t->s ? t->cap - t->n : 0, format, ap);
        va_end(ap);
        if (n < 0) return;
        if (t->s && t->n + (size_t)n < t->cap) {
            t->n += (size_t)n;
            return;
        }
        t->cap = (t->cap + (size_t)n + 1) * 2;
        t->s = realloc(t->s, t->cap);
    }
}

static int needs_eye(const struct ffp_key *k)
{
    if (k->lighting || k->clip || k->point_atten || (k->fog && !k->fog_coord)) return 1;
    for (int u = 0; u < k->nunits; ++u)
        for (int c = 0; c < 4; ++c)
            if ((k->unit[u].gen & (1u << c)) && k->unit[u].gen_mode[c] != G_OBJECT) return 1;
    return 0;
}

static int needs_normal(const struct ffp_key *k)
{
    if (k->lighting) return 1;
    for (int u = 0; u < k->nunits; ++u)
        for (int c = 0; c < 4; ++c)
            if ((k->unit[u].gen & (1u << c)) && k->unit[u].gen_mode[c] >= G_SPHERE) return 1;
    return 0;
}

static int has_secondary(const struct ffp_key *k)
{
    return k->color_sum || (k->lighting && k->separate_specular) || (k->partner == 1 + MGL_VERTEX && (k->varyings & MGL_VARYING_SECONDARY));
}

static int uses_texgen(const struct ffp_key *k)
{
    for (int u = 0; u < k->nunits; ++u)
        if (k->unit[u].target && k->unit[u].gen) return 1;
    return 0;
}

static void light_side(struct text *t, const struct ffp_key *k, const char *side, const char *n, int back)
{
    int cm = k->color_material && (k->cm_face & (back ? 2 : 1)) ? k->color_material : 0;
    const char *mat = back ? "mgl_BackMaterial" : "mgl_FrontMaterial";
    put(t, "    {\n");
    put(t, "        vec4 ma = %s, md = %s, ms = %s, me = %s;\n", cm == 1 || cm == 5 ? "mgl_Color" : back ? "mgl_BackMaterialAmbient" : "mgl_FrontMaterialAmbient",
        cm == 2 || cm == 5 ? "mgl_Color" : back ? "mgl_BackMaterialDiffuse" : "mgl_FrontMaterialDiffuse",
        cm == 3 ? "mgl_Color" : back ? "mgl_BackMaterialSpecular" : "mgl_FrontMaterialSpecular",
        cm == 4 ? "mgl_Color" : back ? "mgl_BackMaterialEmission" : "mgl_FrontMaterialEmission");
    put(t, "        float shine = %sShininess;\n", mat);
    put(t, "        vec4 c = me + ma * mgl_LightModelAmbient;\n        vec4 sp = vec4(0.0);\n");
    for (int i = 0; i < 8; ++i) {
        if (!(k->lights & (1u << i))) continue;
        put(t, "        {\n");
        put(t, "            vec4 lp = mgl_LightPosition[%d];\n            vec3 L;\n            float att = 1.0;\n", i);
        put(t, "            if (lp.w != 0.0) {\n");
        put(t, "                vec3 d = lp.xyz - ecPos.xyz;\n                float dist = length(d);\n");
        put(t, "                L = d / max(dist, 1e-20);\n");
        put(t, "                vec4 A = mgl_LightAttenuation[%d];\n", i);
        put(t, "                att = 1.0 / max(A.x + A.y * dist + A.z * dist * dist, 1e-20);\n");
        put(t, "                vec4 S = mgl_LightSpot[%d];\n", i);
        put(t, "                if (S.y != 180.0) {\n");
        put(t, "                    float sd = dot(-L, normalize(mgl_LightSpotDirection[%d].xyz));\n", i);
        put(t, "                    att *= sd >= S.z ? pow(max(sd, 0.0), S.x) : 0.0;\n                }\n");
        put(t, "            } else {\n                L = normalize(lp.xyz);\n            }\n");
        put(t, "            float nl = max(dot(%s, L), 0.0);\n", n);
        put(t, "            vec3 H = normalize(L + %s);\n", k->local_viewer ? "normalize(-ecPos.xyz)" : "vec3(0.0, 0.0, 1.0)");
        put(t, "            float nh = max(dot(%s, H), 0.0);\n", n);
        put(t, "            float spec = nl > 0.0 ? (nh > 0.0 ? pow(nh, shine) : (shine == 0.0 ? 1.0 : 0.0)) : 0.0;\n");
        put(t, "            c += att * (ma * mgl_LightAmbient[%d] + nl * md * mgl_LightDiffuse[%d]);\n", i, i);
        put(t, "            sp += att * spec * ms * mgl_LightSpecular[%d];\n", i);
        put(t, "        }\n");
    }
    put(t, "        c.a = md.a;\n");
    if (k->separate_specular) put(t, "        mgl_%sSecondaryColor = clamp(vec4(sp.rgb, 0.0), 0.0, 1.0);\n", side);
    else put(t, "        c.rgb += sp.rgb;\n");
    put(t, "        mgl_%sColor = clamp(c, 0.0, 1.0);\n    }\n", side);
}

static void blend(struct text *t, const struct ffp_key *k, int normal)
{
    static const char part[] = "xyzw";
    put(t, "    vec4 w = mgl_Weight;\n");
    if (k->blend_unity == 2) put(t, "    w.w = 0.0;\n");
    if (k->blend_unity == 1) {
        put(t, "    w.%c = 1.0", part[k->blend - 1]);
        for (int u = 0; u < k->blend - 1; ++u) put(t, " - w.%c", part[u]);
        put(t, ";\n");
    }
    put(t, "    vec4 ecPos = w.x * (mgl_ModelViewMatrix * mgl_Vertex);\n");
    if (normal) put(t, "    vec3 n = w.x * (mgl_NormalMatrix * mgl_Normal.xyz);\n");
    for (int u = 1; u < k->blend; ++u) {
        put(t, "    ecPos += w.%c * (mgl_BlendMatrix[%d] * mgl_Vertex);\n", part[u], u - 1);
        if (normal) put(t, "    n += w.%c * (mgl_BlendMatrixInverseTranspose[%d] * vec4(mgl_Normal.xyz, 0.0)).xyz;\n", part[u], u - 1);
    }
    put(t, "    gl_Position = mgl_ProjectionMatrix * ecPos;\n");
}

static char *vertex_source(const struct ffp_key *k)
{
    struct text t = {0};
    const char *fl = k->flat ? "flat " : "";
    int eye = needs_eye(k) || k->blend, normal = needs_normal(k), second = has_secondary(k);
    put(&t, "#version 330\n");
    int coords = k->coords ? 8 : k->nunits;
    put(&t, "in vec4 mgl_Vertex;\nin vec4 mgl_Color;\n");
    if (normal) put(&t, "in vec4 mgl_Normal;\n");
    if (k->color_sum) put(&t, "in vec4 mgl_SecondaryColor;\n");
    if (k->fog && k->fog_coord) put(&t, "in vec4 mgl_FogCoord;\n");
    for (int u = 0; u < k->nunits; ++u) {
        const struct unit_key *uk = &k->unit[u];
        if (uk->target && !uk->coord_replace && uk->gen != 15) put(&t, "in vec4 mgl_MultiTexCoord%d;\n", u);
    }
    put(&t, "uniform mat4 mgl_ModelViewProjectionMatrix;\nuniform vec4 mgl_Point;\n");
    if (eye) put(&t, "uniform mat4 mgl_ModelViewMatrix;\n");
    if (normal) put(&t, "uniform mat3 mgl_NormalMatrix;\n");
    if (k->nunits) put(&t, "uniform mat4 mgl_TextureMatrix[%d];\n", k->nunits);
    if (uses_texgen(k)) put(&t, "uniform vec4 mgl_ffp_TexGen[%d];\n", k->nunits * 8);
    if (k->point_atten) put(&t, "uniform vec4 mgl_ffp_PointAttenuation;\n");
    if (k->point_size) put(&t, "in vec4 mgl_PointSize;\n");
    if (k->blend) {
        put(&t, "in vec4 mgl_Weight;\nuniform mat4 mgl_ProjectionMatrix, mgl_BlendMatrix[3];\n");
        if (normal) put(&t, "uniform mat4 mgl_BlendMatrixInverseTranspose[3];\n");
    }
    if (k->clip) put(&t, "uniform vec4 mgl_ClipPlane[8];\nout float gl_ClipDistance[8];\n");
    if (k->lighting) {
        put(&t, "uniform vec4 mgl_LightModelAmbient;\n");
        put(&t, "uniform vec4 mgl_LightAmbient[8], mgl_LightDiffuse[8], mgl_LightSpecular[8], mgl_LightPosition[8];\n");
        put(&t, "uniform vec4 mgl_LightSpotDirection[8], mgl_LightSpot[8], mgl_LightAttenuation[8];\n");
        put(&t, "uniform vec4 mgl_FrontMaterialAmbient, mgl_FrontMaterialDiffuse, mgl_FrontMaterialSpecular, mgl_FrontMaterialEmission;\n");
        put(&t, "uniform float mgl_FrontMaterialShininess;\n");
        if (k->two_side) {
            put(&t, "uniform vec4 mgl_BackMaterialAmbient, mgl_BackMaterialDiffuse, mgl_BackMaterialSpecular, mgl_BackMaterialEmission;\n");
            put(&t, "uniform float mgl_BackMaterialShininess;\n");
        }
    }
    put(&t, "%sout vec4 mgl_FrontColor;\n", fl);
    if (k->two_side && k->lighting) put(&t, "%sout vec4 mgl_BackColor;\n", fl);
    if (second) {
        put(&t, "%sout vec4 mgl_FrontSecondaryColor;\n", fl);
        if (k->two_side && k->lighting) put(&t, "%sout vec4 mgl_BackSecondaryColor;\n", fl);
    }
    if (coords) put(&t, "out vec4 mgl_TexCoord[%d];\n", coords);
    if (k->fog) put(&t, "out float mgl_FogFragCoord;\n");
    put(&t, "void main() {\n");
    if (k->blend) {
        blend(&t, k, normal);
    } else {
        put(&t, "    gl_Position = mgl_ModelViewProjectionMatrix * mgl_Vertex;\n");
        if (eye) put(&t, "    vec4 ecPos = mgl_ModelViewMatrix * mgl_Vertex;\n");
        if (normal) put(&t, "    vec3 n = mgl_NormalMatrix * mgl_Normal.xyz;\n");
    }
    if (normal) {
        if (k->normalize) put(&t, k->normalize == 2 ? "    n /= length(mgl_NormalMatrix[2]);\n" : "    n = normalize(n);\n");
    }
    if (k->lighting) {
        light_side(&t, k, "Front", "n", 0);
        if (k->two_side) light_side(&t, k, "Back", "-n", 1);
    } else {
        put(&t, "    mgl_FrontColor = clamp(mgl_Color, 0.0, 1.0);\n");
        if (k->color_sum) put(&t, "    mgl_FrontSecondaryColor = clamp(mgl_SecondaryColor, 0.0, 1.0);\n");
    }
    if (second && k->lighting && !k->separate_specular) {
        put(&t, "    mgl_FrontSecondaryColor = vec4(0.0);\n");
        if (k->two_side) put(&t, "    mgl_BackSecondaryColor = vec4(0.0);\n");
    }
    if (k->coords) put(&t, "    for (int i = 0; i < 8; ++i) mgl_TexCoord[i] = vec4(0.0, 0.0, 0.0, 1.0);\n");
    for (int u = 0; u < k->nunits; ++u) {
        const struct unit_key *uk = &k->unit[u];
        if (!uk->target || uk->coord_replace) {
            if (uk->target) put(&t, "    mgl_TexCoord[%d] = vec4(0.0, 0.0, 0.0, 1.0);\n", u);
            continue;
        }
        if (uk->gen == 15) put(&t, "    {\n        vec4 tc = vec4(0.0, 0.0, 0.0, 1.0);\n");
        else put(&t, "    {\n        vec4 tc = mgl_MultiTexCoord%d;\n", u);
        if (uk->gen) {
            int sphere = 0, reflect = 0;
            for (int c = 0; c < 4; ++c) {
                if (!(uk->gen & (1u << c))) continue;
                sphere |= uk->gen_mode[c] == G_SPHERE;
                reflect |= uk->gen_mode[c] == G_REFLECTION;
            }
            if (sphere || reflect) put(&t, "        vec3 r = reflect(normalize(ecPos.xyz), n);\n");
            if (sphere) put(&t, "        float m = 2.0 * sqrt(r.x * r.x + r.y * r.y + (r.z + 1.0) * (r.z + 1.0));\n");
            static const char comps[] = "xyzw";
            for (int c = 0; c < 4; ++c) {
                if (!(uk->gen & (1u << c))) continue;
                switch (uk->gen_mode[c]) {
                case G_OBJECT: put(&t, "        tc.%c = dot(mgl_ffp_TexGen[%d], mgl_Vertex);\n", comps[c], u * 8 + c); break;
                case G_EYE: put(&t, "        tc.%c = dot(mgl_ffp_TexGen[%d], ecPos);\n", comps[c], u * 8 + 4 + c); break;
                case G_SPHERE: put(&t, "        tc.%c = %s;\n", comps[c], c == 0 ? "r.x / m + 0.5" : c == 1 ? "r.y / m + 0.5" : "0.0"); break;
                case G_REFLECTION: put(&t, "        tc.%c = %s;\n", comps[c], c < 3 ? (c == 0 ? "r.x" : c == 1 ? "r.y" : "r.z") : "1.0"); break;
                case G_NORMAL: put(&t, "        tc.%c = %s;\n", comps[c], c < 3 ? (c == 0 ? "n.x" : c == 1 ? "n.y" : "n.z") : "1.0"); break;
                default: break;
                }
            }
        }
        if (uk->identity) put(&t, "        mgl_TexCoord[%d] = tc;\n    }\n", u);
        else put(&t, "        mgl_TexCoord[%d] = mgl_TextureMatrix[%d] * tc;\n    }\n", u, u);
    }
    if (k->fog) {
        if (k->fog_coord) put(&t, "    mgl_FogFragCoord = abs(mgl_FogCoord.x);\n");
        else put(&t, "    mgl_FogFragCoord = abs(ecPos.z);\n");
    }
    for (int i = 0; i < 8; ++i)
        if (k->clip & (1u << i)) put(&t, "    gl_ClipDistance[%d] = dot(mgl_ClipPlane[%d], ecPos);\n", i, i);
        else if (k->clip) put(&t, "    gl_ClipDistance[%d] = 1.0;\n", i);
    const char *size = k->point_size ? "mgl_PointSize.x" : "mgl_Point.x";
    if (k->point_atten) {
        put(&t, "    float pd = length(ecPos.xyz);\n    vec4 pa = mgl_ffp_PointAttenuation;\n");
        put(&t, "    gl_PointSize = clamp(%s * inversesqrt(max(pa.x + pa.y * pd + pa.z * pd * pd, 1e-20)), max(mgl_Point.y, 1.0), mgl_Point.z);\n", size);
    } else {
        put(&t, "    gl_PointSize = max(%s, 1.0);\n", size);
    }
    put(&t, "}\n");
    return t.s;
}

static const char *operand(struct text *t, char *buf, size_t size, uint8_t src, uint8_t op, int alpha, const struct ffp_key *k, int u)
{
    char s[32];
    switch (src) {
    case 1: snprintf(s, sizeof(s), "mgl_TextureEnvColor[%d]", u); break;
    case 2: snprintf(s, sizeof(s), "primary"); break;
    case 3: snprintf(s, sizeof(s), "c"); break;
    case 4: snprintf(s, sizeof(s), "vec4(0.0)"); break;
    case 5: snprintf(s, sizeof(s), "vec4(1.0)"); break;
    case 0: snprintf(s, sizeof(s), "t%d", u); break;
    default: {
        int n = src - 8;
        if (n < k->nunits && k->unit[n].target) snprintf(s, sizeof(s), "t%d", n);
        else snprintf(s, sizeof(s), "vec4(1.0)");
        break;
    }
    }
    (void)t;
    if (alpha) snprintf(buf, size, op == 3 || op == 1 ? "(1.0 - %s.a)" : "%s.a", s);
    else {
        switch (op) {
        case 1: snprintf(buf, size, "(vec3(1.0) - %s.rgb)", s); break;
        case 2: snprintf(buf, size, "vec3(%s.a)", s); break;
        case 3: snprintf(buf, size, "vec3(1.0 - %s.a)", s); break;
        default: snprintf(buf, size, "%s.rgb", s); break;
        }
    }
    return buf;
}

static void combine(struct text *t, const struct ffp_key *k, int u, int alpha)
{
    const struct unit_key *uk = &k->unit[u];
    char a0[64], a1[64], a2[64];
    const uint8_t *src = alpha ? uk->salpha : uk->srgb, *op = alpha ? uk->oalpha : uk->orgb;
    operand(t, a0, sizeof(a0), src[0], op[0], alpha, k, u);
    operand(t, a1, sizeof(a1), src[1], op[1], alpha, k, u);
    operand(t, a2, sizeof(a2), src[2], op[2], alpha, k, u);
    int func = alpha ? uk->calpha : uk->crgb;
    const char *half = alpha ? "0.5" : "vec3(0.5)";
    char expr[256];
    switch (func) {
    case 0: snprintf(expr, sizeof(expr), "%s", a0); break;
    case 2: snprintf(expr, sizeof(expr), "%s + %s", a0, a1); break;
    case 3: snprintf(expr, sizeof(expr), "%s + %s - %s", a0, a1, half); break;
    case 4: snprintf(expr, sizeof(expr), "%s * %s + %s * (%s - %s)", a0, a2, a1, alpha ? "1.0" : "vec3(1.0)", a2); break;
    case 5: snprintf(expr, sizeof(expr), "%s - %s", a0, a1); break;
    case 6: case 7:
        if (alpha) snprintf(expr, sizeof(expr), "%s * %s", a0, a1);
        else snprintf(expr, sizeof(expr), "vec3(4.0 * dot(%s - vec3(0.5), %s - vec3(0.5)))", a0, a1);
        break;
    default: snprintf(expr, sizeof(expr), "%s * %s", a0, a1); break;
    }
    int scale = alpha ? uk->scale_alpha : uk->scale_rgb;
    if (alpha) put(t, "        float ca = (%s) * %d.0;\n", expr, scale);
    else put(t, "        vec3 crgb = (%s) * %d.0;\n", expr, scale);
}

static void apply_env(struct text *t, const struct ffp_key *k, int u)
{
    const struct unit_key *uk = &k->unit[u];
    int b = uk->base;
    put(t, "    {\n");
    switch (uk->mode) {
    case E_REPLACE:
        if (b == B_ALPHA) put(t, "        c.a = t%d.a;\n", u);
        else if (b == B_LUM || b == B_RGB) put(t, "        c.rgb = t%d.rgb;\n", u);
        else put(t, "        c = t%d;\n", u);
        break;
    case E_DECAL:
        if (b == B_LUM || b == B_RGB) put(t, "        c.rgb = t%d.rgb;\n", u);
        else if (b == B_LA || b == B_RGBA) put(t, "        c.rgb = mix(c.rgb, t%d.rgb, t%d.a);\n", u, u);
        else put(t, "        c = t%d;\n", u);
        break;
    case E_BLEND:
        if (b == B_ALPHA) put(t, "        c.a *= t%d.a;\n", u);
        else if (b == B_INT) put(t, "        c = mix(c, mgl_TextureEnvColor[%d], t%d);\n", u, u);
        else {
            put(t, "        c.rgb = mix(c.rgb, mgl_TextureEnvColor[%d].rgb, t%d.rgb);\n", u, u);
            if (b == B_LA || b == B_RGBA) put(t, "        c.a *= t%d.a;\n", u);
        }
        break;
    case E_ADD:
        if (b == B_ALPHA) put(t, "        c.a *= t%d.a;\n", u);
        else if (b == B_INT) put(t, "        c = clamp(c + t%d, 0.0, 1.0);\n", u);
        else {
            put(t, "        c.rgb = clamp(c.rgb + t%d.rgb, 0.0, 1.0);\n", u);
            if (b == B_LA || b == B_RGBA) put(t, "        c.a *= t%d.a;\n", u);
        }
        break;
    case E_COMBINE:
        combine(t, k, u, 0);
        combine(t, k, u, 1);
        if (uk->crgb == 7) put(t, "        c = clamp(vec4(crgb, crgb.r), 0.0, 1.0);\n");
        else put(t, "        c = clamp(vec4(crgb, ca), 0.0, 1.0);\n");
        break;
    default:
        if (b == B_ALPHA) put(t, "        c.a *= t%d.a;\n", u);
        else if (b == B_LUM || b == B_RGB) put(t, "        c.rgb *= t%d.rgb;\n", u);
        else put(t, "        c *= t%d;\n", u);
        break;
    }
    put(t, "    }\n");
}

static int needs_env_color(const struct ffp_key *k)
{
    for (int u = 0; u < k->nunits; ++u) {
        const struct unit_key *uk = &k->unit[u];
        if (!uk->target) continue;
        if (uk->mode == E_BLEND) return 1;
        if (uk->mode == E_COMBINE)
            for (int a = 0; a < 3; ++a)
                if (uk->srgb[a] == 1 || uk->salpha[a] == 1) return 1;
    }
    return 0;
}

static char *fragment_source(const struct ffp_key *k)
{
    struct text t = {0};
    const char *fl = k->flat ? "flat " : "";
    int second = has_secondary(k), two = k->two_side && k->lighting;
    put(&t, "#version 330\n");
    int primary = !k->partner || (k->varyings & MGL_VARYING_COLOR), coords = !k->partner || k->coords;
    if (primary) put(&t, "%sin vec4 mgl_FrontColor;\n", fl);
    if (two) put(&t, "%sin vec4 mgl_BackColor;\n", fl);
    if (second) {
        put(&t, "%sin vec4 mgl_FrontSecondaryColor;\n", fl);
        if (two) put(&t, "%sin vec4 mgl_BackSecondaryColor;\n", fl);
    }
    if (k->nunits && coords) put(&t, "in vec4 mgl_TexCoord[%d];\n", k->nunits);
    if (k->fog) put(&t, "in float mgl_FogFragCoord;\nuniform vec4 mgl_FogColor;\nuniform vec4 mgl_FogParams;\n");
    if (k->alpha) put(&t, "uniform vec4 mgl_AlphaRef;\n");
    if (needs_env_color(k)) put(&t, "uniform vec4 mgl_TextureEnvColor[%d];\n", k->nunits);
    static const char *samplers[] = {"", "sampler1D", "sampler2D", "sampler3D", "samplerCube", "sampler2D"};
    for (int u = 0; u < k->nunits; ++u)
        if (k->unit[u].target) put(&t, "uniform %s%s mgl_Texture%d;\n", samplers[k->unit[u].target], k->unit[u].shadow ? "Shadow" : "", u);
    if (k->outputs > 1)
        for (int o = 0; o < k->outputs; ++o) put(&t, "layout(location = %d) out vec4 mgl_FragData%d;\n", o, o);
    else put(&t, "out vec4 mgl_FragColor;\n");
    put(&t, "void main() {\n");
    if (two) put(&t, "    vec4 primary = gl_FrontFacing ? mgl_FrontColor : mgl_BackColor;\n");
    else put(&t, "    vec4 primary = %s;\n", primary ? "mgl_FrontColor" : "vec4(1.0)");
    put(&t, "    vec4 c = primary;\n");
    for (int u = 0; u < k->nunits; ++u) {
        const struct unit_key *uk = &k->unit[u];
        if (!uk->target) continue;
        char coord[96];
        if (uk->coord_replace) snprintf(coord, sizeof(coord), "vec4(gl_PointCoord, 0.0, 1.0)");
        else if (coords) snprintf(coord, sizeof(coord), "mgl_TexCoord[%d]", u);
        else snprintf(coord, sizeof(coord), "vec4(0.0, 0.0, 0.0, 1.0)");
        if (uk->shadow) {
            put(&t, "    vec4 t%d;\n    {\n        vec3 p = %s.xyz / %s.w;\n", u, coord, coord);
            if (uk->target == T_RECT) put(&t, "        p.xy /= vec2(textureSize(mgl_Texture%d, 0));\n", u);
            put(&t, "        float s = texture(mgl_Texture%d, p);\n", u);
            put(&t, "        t%d = vec4(%s);\n    }\n", u, uk->base == B_ALPHA ? "0.0, 0.0, 0.0, s" : uk->base == B_INT ? "s" : "s, s, s, 1.0");
            continue;
        }
        switch (uk->target) {
        case T_1D: put(&t, "    vec4 t%d = texture(mgl_Texture%d, %s.x / %s.w);\n", u, u, coord, coord); break;
        case T_3D: put(&t, "    vec4 t%d = textureProj(mgl_Texture%d, %s);\n", u, u, coord); break;
        case T_CUBE: put(&t, "    vec4 t%d = texture(mgl_Texture%d, %s.xyz);\n", u, u, coord); break;
        case T_RECT:
            put(&t, "    vec4 t%d = texture(mgl_Texture%d, (%s.xy / %s.w) / vec2(textureSize(mgl_Texture%d, 0)));\n", u, u, coord, coord, u);
            break;
        default: put(&t, "    vec4 t%d = textureProj(mgl_Texture%d, %s);\n", u, u, coord); break;
        }
    }
    for (int u = 0; u < k->nunits; ++u)
        if (k->unit[u].target) apply_env(&t, k, u);
    if (second) {
        if (two) put(&t, "    c.rgb = clamp(c.rgb + (gl_FrontFacing ? mgl_FrontSecondaryColor : mgl_BackSecondaryColor).rgb, 0.0, 1.0);\n");
        else put(&t, "    c.rgb = clamp(c.rgb + mgl_FrontSecondaryColor.rgb, 0.0, 1.0);\n");
    }
    if (k->fog) {
        if (k->fog == 1) put(&t, "    float fogf = (mgl_FogParams.z - mgl_FogFragCoord) * mgl_FogParams.w;\n");
        else if (k->fog == 2) put(&t, "    float fogf = exp(-mgl_FogParams.x * mgl_FogFragCoord);\n");
        else put(&t, "    float fogd = mgl_FogParams.x * mgl_FogFragCoord;\n    float fogf = exp(-fogd * fogd);\n");
        put(&t, "    c.rgb = mix(mgl_FogColor.rgb, c.rgb, clamp(fogf, 0.0, 1.0));\n");
    }
    if (k->alpha) {
        static const char *ops[] = {"false", "<", "==", "<=", ">", "!=", ">=", "true"};
        int f = k->alpha - 1;
        if (f == 0) put(&t, "    discard;\n");
        else if (f < 7) put(&t, "    if (!(c.a %s mgl_AlphaRef.x)) discard;\n", ops[f]);
    }
    if (k->outputs > 1)
        for (int o = 0; o < k->outputs; ++o) put(&t, "    mgl_FragData%d = c;\n", o);
    else put(&t, "    mgl_FragColor = c;\n");
    put(&t, "}\n");
    return t.s;
}

/* programs */

static const struct mgl_sl_binding attribute_bindings[] = {
    {"mgl_Weight", MGL_ATTRIB_WEIGHT}, {"mgl_Vertex", MGL_ATTRIB_VERTEX}, {"mgl_Normal", MGL_ATTRIB_NORMAL}, {"mgl_Color", MGL_ATTRIB_COLOR},
    {"mgl_SecondaryColor", MGL_ATTRIB_SECONDARY_COLOR}, {"mgl_FogCoord", MGL_ATTRIB_FOG_COORD}, {"mgl_PointSize", MGL_ATTRIB_POINT_SIZE},
    {"mgl_MultiTexCoord0", MGL_ATTRIB_TEXCOORD0}, {"mgl_MultiTexCoord1", MGL_ATTRIB_TEXCOORD0 + 1},
    {"mgl_MultiTexCoord2", MGL_ATTRIB_TEXCOORD0 + 2}, {"mgl_MultiTexCoord3", MGL_ATTRIB_TEXCOORD0 + 3},
    {"mgl_MultiTexCoord4", MGL_ATTRIB_TEXCOORD0 + 4}, {"mgl_MultiTexCoord5", MGL_ATTRIB_TEXCOORD0 + 5},
    {"mgl_MultiTexCoord6", MGL_ATTRIB_TEXCOORD0 + 6}, {"mgl_MultiTexCoord7", MGL_ATTRIB_TEXCOORD0 + 7},
};

char *s32_gl_invariant_position(const char *text);

static struct mgl_program *link_sources(struct mgl_ctx *ctx, const char *vs, const char *fs, const uint8_t *rect_units)
{
    struct mgl_program *p = calloc(1, sizeof(*p));
    strcpy(p->title, "the fixed function");
    char *invariant = vs ? s32_gl_invariant_position(vs) : NULL;
    const char *sources[MGL_STAGES] = {invariant ? invariant : vs, fs};
    int ok;
    @autoreleasepool {
        ok = mgl_sl_link(sources, attribute_bindings, (int)(sizeof(attribute_bindings) / sizeof(attribute_bindings[0])),
                         NULL, 0, &p->sl);
        if (!ok) {
            mgl_log("fixed-function program did not link: %s", p->sl.log ? p->sl.log : "");
            mgl_sl_free(&p->sl);
            free(p);
            free(invariant);
            return NULL;
        }
        p->linked = 1;
        for (int s = 0; s < MGL_STAGES; ++s)
            if (p->sl.msl[s]) p->builds[s] = mgl_build_begin(ctx->device, p->sl.msl[s], s, p->title), p->building = 1;
        mgl_program_finish(p);
        ok = p->linked;
    }
    free(invariant);
    if (!ok) {
        mgl_program_release(ctx, p);
        return NULL;
    }
    for (int s = 0; s < MGL_STAGES; ++s)
        if (p->sl.default_size[s] > 0) {
            p->defaults[s] = calloc(1, (size_t)p->sl.default_size[s]);
            p->defaults_dirty[s] = 1;
        }
    p->sampler_units = calloc((size_t)(p->sl.nsamplers + 1), sizeof(GLint));
    mgl_program_index(p);
    for (int k = 0; k < p->nsampled; ++k) {
        struct mgl_sl_uniform *u = &p->sl.uniforms[p->sampled[k]];
        if (strncmp(u->name, "mgl_Texture", 11)) continue;
        int unit = atoi(u->name + 11);
        p->sampler_units[u->slot] = unit;
        if (u->shadow) p->shadows = 1;
        if (rect_units && rect_units[unit]) u->target = GL_TEXTURE_RECTANGLE;
    }
    mgl_legacy_link(p);
    p->linked = 1;
    p->serial = mgl_next_program_serial();
    p->log = strdup("");
    return p;
}

static struct mgl_ffp_entry *generate(struct mgl_ctx *ctx, const struct ffp_key *k)
{
    struct mgl_ffp_entry *e = calloc(1, sizeof(*e));
    e->key = *k;
    e->texgen = e->atten = -1;
    char *vs = k->partner == 1 + MGL_FRAGMENT ? NULL : vertex_source(k), *fs = k->partner == 1 + MGL_VERTEX ? NULL : fragment_source(k);
    uint8_t rect[MGL_FFP_UNITS] = {0};
    for (int u = 0; u < k->nunits; ++u) rect[u] = k->unit[u].target == T_RECT;
    e->program = link_sources(ctx, vs, fs, rect);
    if (!e->program) mgl_log("fixed-function shader source:\n%s\n%s", vs ? vs : "", fs ? fs : "");
    free(vs);
    free(fs);
    if (e->program) {
        e->texgen = mgl_program_uniform(e->program, "mgl_ffp_TexGen");
        e->atten = mgl_program_uniform(e->program, "mgl_ffp_PointAttenuation");
    }
    return e;
}

static uint32_t hash_key(const struct ffp_key *k)
{
    const uint8_t *p = (const uint8_t *)k;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof(*k); ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

static struct mgl_ffp_entry *lookup(struct mgl_ctx *ctx, const struct ffp_key *k)
{
    struct mgl_ffp *f = ctx->ffp;
    if (f->table_count * 2 >= f->table_size) {
        int old = f->table_size;
        struct mgl_ffp_entry **entries = f->table;
        f->table_size = old ? old * 2 : 64;
        f->table = calloc((size_t)f->table_size, sizeof(*f->table));
        for (int i = 0; i < old; ++i) {
            if (!entries[i]) continue;
            uint32_t s = hash_key(&entries[i]->key) & (uint32_t)(f->table_size - 1);
            while (f->table[s]) s = (s + 1) & (uint32_t)(f->table_size - 1);
            f->table[s] = entries[i];
        }
        free(entries);
    }
    uint32_t s = hash_key(k) & (uint32_t)(f->table_size - 1);
    while (f->table[s]) {
        if (!memcmp(&f->table[s]->key, k, sizeof(*k))) return f->table[s];
        s = (s + 1) & (uint32_t)(f->table_size - 1);
    }
    struct mgl_ffp_entry *e = generate(ctx, k);
    f->table[s] = e;
    ++f->table_count;
    return e;
}

static void store(struct mgl_program *p, int index, int element, const float *v)
{
    const struct mgl_sl_uniform *u = &p->sl.uniforms[index];
    for (int s = 0; s < MGL_STAGES; ++s) {
        if (u->offset[s] < 0 || !p->defaults[s]) continue;
        uint8_t *dst = p->defaults[s] + u->offset[s] + element * (u->stride ? u->stride : 16);
        if (memcmp(dst, v, 16)) {
            memcpy(dst, v, 16);
            p->defaults_dirty[s] = 1;
        }
    }
}

static void fill_extras(struct mgl_ctx *ctx, struct mgl_ffp_entry *e)
{
    struct mgl_program *p = e->program;
    struct mgl_fixed_state *s = &ctx->ffp->s;
    if (e->texgen >= 0) {
        for (int u = 0; u < e->key.nunits; ++u) {
            if (!e->key.unit[u].gen) continue;
            for (int c = 0; c < 4; ++c) {
                store(p, e->texgen, u * 8 + c, s->gen[u][c].object);
                store(p, e->texgen, u * 8 + 4 + c, s->gen[u][c].eye);
            }
        }
    }
    if (e->atten >= 0) {
        float a[4] = {s->point_atten[0], s->point_atten[1], s->point_atten[2], 0};
        store(p, e->atten, 0, a);
    }
}

struct mgl_program *mgl_ffp_program(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = ctx->ffp;
    if (!f) return NULL;
    if (f->current && f->current->key.outputs != draw_outputs(ctx)) f->key_valid = 0;
    if (!(f->key_valid & 1) || (ctx->dirty & MGL_DIRTY_TEXTURES) || !f->current) {
        struct ffp_key k;
        build_key(ctx, &k);
        if (!f->current || memcmp(&k, &f->current->key, sizeof(k))) f->current = lookup(ctx, &k);
        if (f->s.vertex_blend) f->key_valid = 0;
        else f->key_valid |= 1;
    }
    struct mgl_ffp_entry *e = f->current;
    struct mgl_program *p = e ? e->program : NULL;
    if (p != f->effective) {
        f->effective = p;
        ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
    }
    if (p && (e->texgen >= 0 || e->atten >= 0)) fill_extras(ctx, e);
    return p;
}

/* The fixed function for one stage of a draw whose program has only the other. */

static void partner_key(struct mgl_ctx *ctx, struct ffp_key *k, int stage, unsigned varyings)
{
    const struct mgl_fixed_state *s = &ctx->ffp->s;
    build_key(ctx, k);
    k->partner = (uint8_t)(1 + stage);
    k->varyings = (uint8_t)(varyings & (MGL_VARYING_COORDS - 1));
    k->coords = (uint8_t)(varyings / MGL_VARYING_COORDS);
    if (stage == MGL_FRAGMENT) {
        k->lighting = k->lights = k->two_side = k->local_viewer = k->separate_specular = k->normalize = k->color_material = k->cm_face = 0;
        k->clip = k->point_atten = k->point_size = k->blend = k->blend_unity = k->fog_coord = 0;
        k->color_sum = s->color_sum && (varyings & MGL_VARYING_SECONDARY);
        if (!(varyings & MGL_VARYING_FOG)) k->fog = 0;
        for (int u = 0; u < MGL_FFP_UNITS; ++u) k->unit[u].gen = k->unit[u].identity = 0, memset(k->unit[u].gen_mode, 0, 4);
        return;
    }
    k->alpha = k->flat = k->outputs = k->nunits = 0;
    k->color_sum = !k->lighting && (varyings & MGL_VARYING_SECONDARY);
    k->fog = (varyings & MGL_VARYING_FOG) != 0;
    k->fog_coord = k->fog && s->fog_source == GL_FOG_COORD;
    memset(k->unit, 0, sizeof(k->unit));
    for (int u = 0; u < MGL_FFP_UNITS; ++u) {
        if (!(k->coords & (1u << u))) continue;
        struct unit_key *uk = &k->unit[u];
        uk->target = T_2D;
        uk->identity = (ctx->ffp->texture_identity >> u) & 1;
        uk->gen = (uint8_t)(s->gen_enabled[u] & 15);
        for (int c = 0; c < 4; ++c)
            if (uk->gen & (1u << c)) uk->gen_mode[c] = gen_code(s->gen[u][c].mode);
        k->nunits = (uint8_t)(u + 1);
    }
}

struct mgl_program *mgl_ffp_partner(struct mgl_ctx *ctx, int stage, unsigned varyings)
{
    struct mgl_ffp *f = ctx->ffp;
    if (!f) return NULL;
    struct mgl_ffp_entry *e = f->partner[stage];
    int valid = 2 << stage;
    if (!e || !(f->key_valid & valid) || (ctx->dirty & MGL_DIRTY_TEXTURES) || (unsigned)(e->key.varyings | e->key.coords * MGL_VARYING_COORDS) != varyings ||
        (stage == MGL_FRAGMENT && e->key.outputs != draw_outputs(ctx))) {
        struct ffp_key k;
        partner_key(ctx, &k, stage, varyings);
        if (!e || memcmp(&k, &e->key, sizeof(k))) e = f->partner[stage] = lookup(ctx, &k);
        if (f->s.vertex_blend) f->key_valid = 0;
        else f->key_valid |= valid;
    }
    if (e->program && (e->texgen >= 0 || e->atten >= 0)) fill_extras(ctx, e);
    return e->program;
}

unsigned mgl_ffp_varyings(const char *source)
{
    unsigned found = 0;
    if (strstr(source, "gl_Color") || strstr(source, "gl_FrontColor")) found |= MGL_VARYING_COLOR;
    if (strstr(source, "gl_SecondaryColor") || strstr(source, "gl_FrontSecondaryColor")) found |= MGL_VARYING_SECONDARY;
    if (strstr(source, "gl_FogFragCoord")) found |= MGL_VARYING_FOG;
    for (const char *at = source; (at = strstr(at, "gl_TexCoord")); ++at) {
        const char *index = at + strlen("gl_TexCoord");
        while (*index == ' ') ++index;
        int digit = index[0] == '[' && index[1] >= '0' && index[1] <= '7' && index[2] == ']';
        found |= digit ? MGL_VARYING_COORDS << (index[1] - '0') : MGL_VARYING_COORDS * 255u;
    }
    return found;
}

void mgl_ffp_release_programs(struct mgl_ctx *ctx)
{
    struct mgl_ffp *f = ctx->ffp;
    for (int i = 0; i < f->table_size; ++i) {
        if (!f->table[i]) continue;
        if (f->table[i]->program) mgl_program_release(ctx, f->table[i]->program);
        free(f->table[i]);
    }
    free(f->table);
    f->table = NULL;
    f->table_size = f->table_count = 0;
    f->current = f->partner[MGL_VERTEX] = f->partner[MGL_FRAGMENT] = NULL;
    f->effective = NULL;
}

/* a stage a GLSL program leaves out */

char *mgl_ffp_stage_source(struct mgl_ctx *ctx, int stage, const char *other)
{
    (void)ctx;
    struct text t = {0};
    const char *o = other ? other : "";
    if (stage == MGL_VERTEX) {
        int color = strstr(o, "gl_Color") || strstr(o, "mgl_FrontColor");
        int second = strstr(o, "gl_SecondaryColor") || strstr(o, "mgl_FrontSecondaryColor");
        int tex = strstr(o, "gl_TexCoord") || strstr(o, "mgl_TexCoord");
        int fog = strstr(o, "gl_FogFragCoord") || strstr(o, "mgl_FogFragCoord");
        put(&t, "#version 330\nin vec4 mgl_Vertex;\nuniform mat4 mgl_ModelViewProjectionMatrix;\n");
        if (color) put(&t, "in vec4 mgl_Color;\nout vec4 mgl_FrontColor;\n");
        if (second) put(&t, "in vec4 mgl_SecondaryColor;\nout vec4 mgl_FrontSecondaryColor;\n");
        if (tex) {
            for (int u = 0; u < MGL_FFP_UNITS; ++u) put(&t, "in vec4 mgl_MultiTexCoord%d;\n", u);
            put(&t, "uniform mat4 mgl_TextureMatrix[8];\nout vec4 mgl_TexCoord[8];\n");
        }
        if (fog) put(&t, "uniform mat4 mgl_ModelViewMatrix;\nout float mgl_FogFragCoord;\n");
        put(&t, "void main() {\n    gl_Position = mgl_ModelViewProjectionMatrix * mgl_Vertex;\n");
        if (color) put(&t, "    mgl_FrontColor = clamp(mgl_Color, 0.0, 1.0);\n");
        if (second) put(&t, "    mgl_FrontSecondaryColor = clamp(mgl_SecondaryColor, 0.0, 1.0);\n");
        if (tex)
            for (int u = 0; u < MGL_FFP_UNITS; ++u) put(&t, "    mgl_TexCoord[%d] = mgl_TextureMatrix[%d] * mgl_MultiTexCoord%d;\n", u, u, u);
        if (fog) put(&t, "    mgl_FogFragCoord = abs((mgl_ModelViewMatrix * mgl_Vertex).z);\n");
        put(&t, "}\n");
    } else {
        int color = strstr(o, "gl_FrontColor") || strstr(o, "mgl_FrontColor");
        put(&t, "#version 330\n");
        if (color) put(&t, "in vec4 mgl_FrontColor;\n");
        put(&t, "out vec4 mgl_FragColor;\nvoid main() {\n    mgl_FragColor = %s;\n}\n", color ? "mgl_FrontColor" : "vec4(1.0)");
    }
    return t.s;
}
