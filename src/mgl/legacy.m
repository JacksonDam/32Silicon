#include "fixed.h"
#include "legacy.h"
#include "mgl.h"

#include <stdlib.h>
#include <string.h>

static const struct {
    const char *name;
    int builtin, index;
} names[] = {
    {"mgl_ModelViewMatrix", MGL_B_MODELVIEW, 0},
    {"mgl_ProjectionMatrix", MGL_B_PROJECTION, 0},
    {"mgl_ModelViewProjectionMatrix", MGL_B_MVP, 0},
    {"mgl_TextureMatrix", MGL_B_TEXTURE, -1},
    {"mgl_NormalMatrix", MGL_B_NORMAL, 0},
    {"mgl_ModelViewMatrixInverse", MGL_B_MODELVIEW_INVERSE, 0},
    {"mgl_ProjectionMatrixInverse", MGL_B_PROJECTION_INVERSE, 0},
    {"mgl_ModelViewProjectionMatrixInverse", MGL_B_MVP_INVERSE, 0},
    {"mgl_TextureMatrixInverse", MGL_B_TEXTURE_INVERSE, -1},
    {"mgl_ModelViewMatrixTranspose", MGL_B_MODELVIEW_TRANSPOSE, 0},
    {"mgl_ProjectionMatrixTranspose", MGL_B_PROJECTION_TRANSPOSE, 0},
    {"mgl_ModelViewProjectionMatrixTranspose", MGL_B_MVP_TRANSPOSE, 0},
    {"mgl_TextureMatrixTranspose", MGL_B_TEXTURE_TRANSPOSE, -1},
    {"mgl_ModelViewMatrixInverseTranspose", MGL_B_MODELVIEW_INVERSE_TRANSPOSE, 0},
    {"mgl_ProjectionMatrixInverseTranspose", MGL_B_PROJECTION_INVERSE_TRANSPOSE, 0},
    {"mgl_ModelViewProjectionMatrixInverseTranspose", MGL_B_MVP_INVERSE_TRANSPOSE, 0},
    {"mgl_TextureMatrixInverseTranspose", MGL_B_TEXTURE_INVERSE_TRANSPOSE, -1},
    {"mgl_FogColor", MGL_B_FOG_COLOR, 0},
    {"mgl_FogParams", MGL_B_FOG_PARAMS, 0},
    {"mgl_LightModelAmbient", MGL_B_LIGHT_MODEL_AMBIENT, 0},
    {"mgl_LightAmbient", MGL_B_LIGHT_AMBIENT, -1},
    {"mgl_LightDiffuse", MGL_B_LIGHT_DIFFUSE, -1},
    {"mgl_LightSpecular", MGL_B_LIGHT_SPECULAR, -1},
    {"mgl_LightPosition", MGL_B_LIGHT_POSITION, -1},
    {"mgl_LightHalfVector", MGL_B_LIGHT_HALF_VECTOR, -1},
    {"mgl_LightSpotDirection", MGL_B_LIGHT_SPOT_DIRECTION, -1},
    {"mgl_LightSpot", MGL_B_LIGHT_SPOT, -1},
    {"mgl_LightAttenuation", MGL_B_LIGHT_ATTENUATION, -1},
    {"mgl_FrontMaterialAmbient", MGL_B_MATERIAL_AMBIENT, 0},
    {"mgl_FrontMaterialDiffuse", MGL_B_MATERIAL_DIFFUSE, 0},
    {"mgl_FrontMaterialSpecular", MGL_B_MATERIAL_SPECULAR, 0},
    {"mgl_FrontMaterialEmission", MGL_B_MATERIAL_EMISSION, 0},
    {"mgl_FrontMaterialShininess", MGL_B_MATERIAL_SHININESS, 0},
    {"mgl_BackMaterialAmbient", MGL_B_MATERIAL_AMBIENT, 1},
    {"mgl_BackMaterialDiffuse", MGL_B_MATERIAL_DIFFUSE, 1},
    {"mgl_BackMaterialSpecular", MGL_B_MATERIAL_SPECULAR, 1},
    {"mgl_BackMaterialEmission", MGL_B_MATERIAL_EMISSION, 1},
    {"mgl_BackMaterialShininess", MGL_B_MATERIAL_SHININESS, 1},
    {"mgl_TextureEnvColor", MGL_B_TEXENV_COLOR, -1},
    {"mgl_ClipPlane", MGL_B_CLIP_PLANE, -1},
    {"mgl_ClipEnabled", MGL_B_CLIP_ENABLED, -1},
    {"mgl_BlendMatrix", MGL_B_BLEND, -1},
    {"mgl_BlendMatrixInverseTranspose", MGL_B_BLEND_INVERSE_TRANSPOSE, -1},
    {"mgl_ProgramMatrix", MGL_B_PROGRAM_MATRIX, -1},
    {"mgl_ProgramMatrixInverseTranspose", MGL_B_PROGRAM_MATRIX_INVERSE_TRANSPOSE, -1},
    {"mgl_Point", MGL_B_POINT, 0},
    {"mgl_PointAttenuation", MGL_B_POINT_ATTENUATION, 0},
    {"mgl_EyePlaneS", MGL_B_EYE_PLANE_S, -1},
    {"mgl_EyePlaneT", MGL_B_EYE_PLANE_T, -1},
    {"mgl_EyePlaneR", MGL_B_EYE_PLANE_R, -1},
    {"mgl_EyePlaneQ", MGL_B_EYE_PLANE_Q, -1},
    {"mgl_ObjectPlaneS", MGL_B_OBJECT_PLANE_S, -1},
    {"mgl_ObjectPlaneT", MGL_B_OBJECT_PLANE_T, -1},
    {"mgl_ObjectPlaneR", MGL_B_OBJECT_PLANE_R, -1},
    {"mgl_ObjectPlaneQ", MGL_B_OBJECT_PLANE_Q, -1},
    {"mgl_AlphaRef", MGL_B_ALPHA_REF, 0},
    {"mgl_DepthRange", MGL_B_DEPTH_RANGE, 0},
    {"mgl_ColorClamp", MGL_B_COLOR_CLAMP, 0},
};

int mgl_legacy_builtin(const char *name, int *index)
{
    if (strncmp(name, "mgl_", 4)) return -1;
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k)
        if (!strcmp(names[k].name, name)) {
            if (index) *index = names[k].index;
            return names[k].builtin;
        }
    return -1;
}

static int is_matrix(int which)
{
    return which <= MGL_B_TEXTURE_INVERSE_TRANSPOSE || (which >= MGL_B_BLEND && which <= MGL_B_PROGRAM_MATRIX_INVERSE_TRANSPOSE);
}

__attribute__((weak)) int mgl_legacy_value(struct mgl_ctx *ctx, enum mgl_builtin which, int index, float out[16])
{
    (void)index;
    memset(out, 0, sizeof(float) * 16);
    if (which == MGL_B_NORMAL) {
        out[0] = out[4] = out[8] = 1;
        return 9;
    }
    if (is_matrix(which)) {
        out[0] = out[5] = out[10] = out[15] = 1;
        return 16;
    }
    switch (which) {
    case MGL_B_FOG_PARAMS: out[0] = 1; out[2] = 1; out[3] = 1; break;
    case MGL_B_LIGHT_MODEL_AMBIENT: out[0] = out[1] = out[2] = 0.2f; out[3] = 1; break;
    case MGL_B_LIGHT_SPOT: out[1] = 180; out[2] = -1; break;
    case MGL_B_LIGHT_ATTENUATION: out[0] = 1; break;
    case MGL_B_LIGHT_POSITION: out[2] = 1; break;
    case MGL_B_POINT_ATTENUATION: case MGL_B_EYE_PLANE_S: case MGL_B_OBJECT_PLANE_S: out[0] = 1; break;
    case MGL_B_EYE_PLANE_T: case MGL_B_OBJECT_PLANE_T: out[1] = 1; break;
    case MGL_B_LIGHT_SPOT_DIRECTION: out[2] = -1; break;
    case MGL_B_MATERIAL_AMBIENT: out[0] = out[1] = out[2] = 0.2f; out[3] = 1; break;
    case MGL_B_MATERIAL_DIFFUSE: out[0] = out[1] = out[2] = 0.8f; out[3] = 1; break;
    case MGL_B_MATERIAL_SPECULAR: case MGL_B_MATERIAL_EMISSION: out[3] = 1; break;
    case MGL_B_POINT: out[0] = 1; out[2] = 1e9f; out[3] = 1; break;
    case MGL_B_ALPHA_REF: out[1] = GL_ALWAYS; break;
    case MGL_B_COLOR_CLAMP: out[0] = (float)ctx->clamp_vertex_color; break;
    case MGL_B_DEPTH_RANGE:
        out[0] = (float)ctx->depth_range[0];
        out[1] = (float)ctx->depth_range[1];
        out[2] = out[1] - out[0];
        break;
    default: break;
    }
    return 4;
}

static size_t vector_bytes(const struct mgl_sl_uniform *u)
{
    return sizeof(float) * (u->type == GL_FLOAT ? 1 : u->type == GL_FLOAT_VEC2 ? 2 : u->type == GL_FLOAT_VEC3 ? 3 : 4);
}

static void add_copies(struct mgl_program *p, const struct mgl_sl_uniform *u, int which, int index)
{
    int count = index < 0 ? u->array : 1, stride = u->stride ? u->stride : 64;
    p->copies = realloc(p->copies, sizeof(*p->copies) * (size_t)(p->ncopies + count * MGL_STAGES));
    for (int e = 0; e < count; ++e)
        for (int s = 0; s < MGL_STAGES; ++s) {
            if (u->offset[s] < 0 || !p->defaults[s]) continue;
            struct mgl_builtin_copy *c = &p->copies[p->ncopies++];
            c->from = (uint32_t)mgl_legacy_source(which, index < 0 ? e : index);
            c->to = (uint32_t)(u->offset[s] + e * stride);
            c->stage = (uint8_t)s;
            c->size = (uint8_t)vector_bytes(u);
        }
}

void mgl_legacy_link(struct mgl_program *p)
{
    free(p->builtins);
    free(p->copies);
    p->builtins = NULL;
    p->copies = NULL;
    p->nbuiltins = p->nmatrices = p->ncomputed = p->ncopies = 0;
    p->matrices_filled = 0;
    for (int kind = 0; kind < 3; ++kind) {
        for (int k = 0; k < p->sl.nuniforms; ++k) {
            int index;
            int which = mgl_legacy_builtin(p->sl.uniforms[k].name, &index);
            if (which < 0 || kind != (is_matrix(which) ? 0 : mgl_legacy_source(which, 0) < 0 ? 1 : 2)) continue;
            p->builtins = realloc(p->builtins, sizeof(*p->builtins) * (size_t)(p->nbuiltins + 1));
            p->builtins[p->nbuiltins].uniform = k;
            p->builtins[p->nbuiltins].builtin = which;
            p->builtins[p->nbuiltins].index = index;
            ++p->nbuiltins;
            if (kind == 2) add_copies(p, &p->sl.uniforms[k], which, index);
        }
        if (kind == 0) p->nmatrices = p->nbuiltins;
        if (kind == 1) p->ncomputed = p->nbuiltins;
    }
}

void mgl_legacy_fill(struct mgl_ctx *ctx, struct mgl_program *p)
{
    int changed = 0;
    uint64_t matrices = mgl_matrix_serial(ctx);
    int b = matrices == p->matrices_filled ? p->nmatrices : 0;
    p->matrices_filled = matrices;
    const uint8_t *state = ctx->ffp ? (const uint8_t *)&ctx->ffp->s : NULL;
    for (int k = 0; state && k < p->ncopies; ++k) {
        const struct mgl_builtin_copy *c = &p->copies[k];
        const uint8_t *from = state + c->from;
        uint8_t *to = p->defaults[c->stage] + c->to;
        if (c->size == 16 ? !memcmp(to, from, 16) : !memcmp(to, from, c->size)) continue;
        memcpy(to, from, c->size);
        p->defaults_dirty[c->stage] = 1;
        changed = 1;
    }
    for (int end = state ? p->ncomputed : p->nbuiltins; b < end; ++b) {
        struct mgl_sl_uniform *u = &p->sl.uniforms[p->builtins[b].uniform];
        int count = p->builtins[b].index < 0 ? u->array : 1;
        for (int e = 0; e < count; ++e) {
            float v[16];
            int n = mgl_legacy_value(ctx, (enum mgl_builtin)p->builtins[b].builtin,
                                     p->builtins[b].index < 0 ? e : p->builtins[b].index, v);
            int stride = u->stride ? u->stride : 64;
            int mstride = u->matrix_stride ? u->matrix_stride : 16;
            for (int s = 0; s < MGL_STAGES; ++s) {
                if (u->offset[s] < 0 || !p->defaults[s]) continue;
                uint8_t *dst = p->defaults[s] + u->offset[s] + e * stride;
                uint8_t packed[64];
                size_t size;
                if (n == 16 || n == 9) {
                    int cols = n == 16 ? 4 : 3;
                    memset(packed, 0, sizeof(packed));
                    for (int c = 0; c < cols; ++c) memcpy(packed + c * mstride, v + c * cols, sizeof(float) * (size_t)cols);
                    size = (size_t)(cols - 1) * (size_t)mstride + sizeof(float) * (size_t)cols;
                } else {
                    size = vector_bytes(u);
                    memcpy(packed, v, size);
                }
                if (memcmp(dst, packed, size)) {
                    memcpy(dst, packed, size);
                    p->defaults_dirty[s] = 1;
                    changed = 1;
                }
            }
        }
    }
    if (changed) ctx->dirty |= MGL_DIRTY_UNIFORMS;
}
