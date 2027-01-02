#ifndef S32_MGL_FIXED_H
#define S32_MGL_FIXED_H

#include "mgl.h"
#include "legacy.h"

#include <OpenGL/gltypes.h>

enum {
    MGL_FFP_UNITS = 8,
    MGL_DEPTH_MODELVIEW = 32,
    MGL_DEPTH_PROJECTION = 32,
    MGL_DEPTH_COLOR = 10,
    MGL_DEPTH_TEXTURE = 10,
    MGL_DEPTH_ATTRIB = 16,
    MGL_DEPTH_NAMES = 128,
    MGL_ATTRIB_WEIGHT = 1,
    MGL_ATTRIB_POINT_SIZE = 7,
    MGL_VERTEX_UNITS = 4,
    MGL_PROGRAM_MATRICES = 8,
    MGL_EXTRA_MATRICES = MGL_VERTEX_UNITS - 1 + MGL_PROGRAM_MATRICES,
    MGL_DEPTH_PROGRAM = 2,
    MGL_ATTRIB_EDGE_FLAG = MGL_ATTRIBS,
    MGL_TEX_1D = 1,
    MGL_TEX_2D = 2,
    MGL_TEX_3D = 4,
    MGL_TEX_CUBE = 8,
    MGL_TEX_RECT = 16,
};

struct mgl_texenv {
    GLenum mode, combine_rgb, combine_alpha;
    GLenum src_rgb[3], src_alpha[3], op_rgb[3], op_alpha[3];
    GLfloat color[4], scale_rgb, scale_alpha, lod_bias;
    int coord_replace;
};

struct mgl_texgen {
    GLenum mode;
    GLfloat object[4], eye[4];
};

struct mgl_light {
    GLfloat ambient[4], diffuse[4], specular[4], position[4], spot_direction[4];
    GLfloat spot_exponent, spot_cutoff, attenuation[3];
};

struct mgl_material {
    GLfloat ambient[4], diffuse[4], specular[4], emission[4], shininess;
};

enum {
    MGL_COLOR_TABLE,
    MGL_CONVOLUTION_1D = 3,
    MGL_SEPARABLE = 5,
    MGL_HISTOGRAM,
    MGL_MINMAX,
    MGL_PIXEL_CAPS,
};

struct mgl_pixel_mode {
    int map_color, map_stencil, index_shift, index_offset;
    GLfloat depth_scale, depth_bias, conv_scale[4], conv_bias[4], matrix_scale[4], matrix_bias[4];
    int enabled[MGL_PIXEL_CAPS];
};

struct mgl_grid {
    int segments;
    float from, to;
};

struct mgl_fixed_state {
    GLenum matrix_mode;
    unsigned tex_enabled[MGL_FFP_UNITS];
    struct mgl_texenv env[MGL_FFP_UNITS];
    struct mgl_texgen gen[MGL_FFP_UNITS][4];
    unsigned gen_enabled[MGL_FFP_UNITS];
    int alpha_test;
    GLenum alpha_func;
    GLfloat alpha_ref;
    int fog;
    GLenum fog_mode, fog_source;
    GLfloat fog_color[4], fog_density, fog_start, fog_end;
    int lighting;
    unsigned lights;
    struct mgl_light light[8];
    GLfloat model_ambient[4];
    int two_side, local_viewer;
    GLenum color_control;
    struct mgl_material material[2];
    int color_material;
    GLenum cm_face, cm_mode;
    int normalize, rescale_normal;
    GLenum shade_model;
    int color_sum;
    unsigned clip_enabled;
    GLfloat clip[8][4];
    int point_smooth, point_sprite, line_stipple, polygon_stipple, color_logic_op, index_logic_op;
    GLenum logic_op;
    GLfloat point_min, point_max, point_fade, point_atten[3];
    GLint stipple_factor;
    GLushort stipple_pattern;
    uint32_t stipple[32];
    GLfloat raster[4], raster_color[4], raster_secondary[4], raster_tex[4], raster_distance;
    int raster_valid;
    GLfloat zoom[2];
    unsigned maps;
    GLenum hints[9];
    struct mgl_grid grids[3];
    GLfloat fog_index;
    int raster_unclipped;
    GLenum point_origin;
    GLfloat color_indexes[2][3];
    GLfloat color_bias[4], color_scale[4];
    struct mgl_pixel_mode pixel;
    GLfloat index, raster_index, clear_index;
    GLuint index_mask;
    unsigned attrib_maps[2];
    int vertex_blend, weight_unity, vertex_units;
};

struct mgl_kept_texture {
    struct mgl_texture *texture;
    struct mgl_sampler_params sampler;
    int base_level, max_level, generate_mipmap;
    GLfloat priority;
    GLenum depth_mode;
};

struct mgl_attrib_frame {
    struct mgl_kept_texture *textures;
    int ntextures;
    GLbitfield mask;
    struct mgl_fixed_state fixed;
    GLfloat current[MGL_ATTRIBS + 1][4];
    GLint viewport[4], scissor[4];
    GLdouble depth_range[2], clear_depth;
    int scissor_test, cull, depth_test, stencil_test, polygon_offset_fill, polygon_offset_line, multisample, dither,
        line_smooth, polygon_smooth, sample_alpha, program_point_size, framebuffer_srgb, polygon_offset_point, depth_clamp,
        depth_bounds_test, vertex_two_side, arb_enabled[MGL_STAGES];
    GLdouble depth_bounds[2];
    GLenum cull_face, front_face, polygon_mode, polygon_mode_back, depth_func;
    GLboolean depth_mask;
    GLfloat polygon_factor, polygon_units, line_width, point_size, clear_color[4], clear_accum[4], blend_color[4];
    struct mgl_blend blend[MGL_DRAW_BUFFERS];
    struct mgl_stencil_face stencil[3];
    int stencil_two_side, stencil_back, sample_coverage, sample_alpha_one, vertex_point_size;
    GLenum active_stencil_face;
    GLfloat coverage_value;
    GLboolean coverage_invert;
    GLint clear_integer[4];
    int clear_is_integer;
    GLint clear_stencil;
    GLuint active_unit, list_base;
    struct mgl_texture *units[MGL_UNITS][8];
    GLenum draw_buffers[MGL_DRAW_BUFFERS], read_buffer;
};

struct mgl_client_frame {
    GLbitfield mask;
    struct mgl_attrib attribs[MGL_ATTRIBS], others[MGL_ATTRIBS], edge_flags, indices;
    uint16_t fixed;
    uint8_t used, both;
    GLuint client_unit;
    struct mgl_buffer *array_buffer;
    GLint pack_alignment, unpack_alignment, unpack_row_length, unpack_image_height, unpack_skip_rows,
        unpack_skip_pixels, unpack_skip_images, pack_row_length, pack_skip_rows, pack_skip_pixels, pack_image_height, pack_skip_images;
    GLboolean pack_swap, unpack_swap, pack_lsb, unpack_lsb, unpack_client_storage;
};

struct mgl_ffp_entry;
struct mgl_list;
struct mgl_joined;

struct mgl_imm {
    struct mgl_imm_owner *owner;
    int active;
    GLenum mode;
    MTLPrimitiveType prim;
    unsigned layout;
    int nlocs;
    uint8_t locs[MGL_ATTRIBS + 1];
    int stride;
    float *verts;
    size_t nverts, cap_verts, begin_vertex;
    uint32_t *idx;
    size_t nidx, cap_idx;
    struct mgl_program *program;
    struct mgl_vao vao;
};

struct mgl_map {
    int order[2], size;
    float domain[4];
    float *points;
};

struct mgl_select {
    GLuint *values;
    GLsizei size, used;
    int set, hits, hit, overflow, depth;
    float near, far;
    GLuint names[MGL_DEPTH_NAMES];
};

struct mgl_feedback {
    GLfloat *values;
    GLsizei size, used;
    int set;
    GLenum type;
};

struct mgl_shading {
    float modelview[16], projection[16], mvp[16], texture[16], normal[9];
    float blend[MGL_VERTEX_UNITS - 1][16], blend_normal[MGL_VERTEX_UNITS - 1][16];
};

struct mgl_shaded {
    float clip[4], eye[4], color[2][4], secondary[2][4], tex[4], distance[8];
};

struct mgl_ffp {
    struct mgl_fixed_state s;
    float modelview[MGL_DEPTH_MODELVIEW][16];
    float color_matrix[MGL_DEPTH_COLOR][16];
    float projection[MGL_DEPTH_PROJECTION][16];
    float texture[MGL_FFP_UNITS][MGL_DEPTH_TEXTURE][16];
    float extra[MGL_EXTRA_MATRICES][MGL_DEPTH_MODELVIEW][16];
    int extra_depth[MGL_EXTRA_MATRICES];
    int modelview_depth, projection_depth, texture_depth[MGL_FFP_UNITS], color_depth;
    float mvp[16], normal[9];
    int mvp_valid, normal_valid;
    uint64_t matrix_serial;
    unsigned texture_identity;
    GLuint client_unit;
    int elements_on;
    GLenum elements_type;
    uint32_t elements;

    struct mgl_attrib_frame *attrib_stack[MGL_DEPTH_ATTRIB];
    int attrib_depth;
    struct mgl_client_frame *client_stack[MGL_DEPTH_ATTRIB];
    int client_depth;

    int key_valid;
    struct mgl_ffp_entry *current, *partner[MGL_STAGES];
    struct mgl_ffp_entry **table;
    int table_size, table_count;
    struct mgl_program *effective;

    struct mgl_imm imm;
    struct mgl_vao shadow;
    struct mgl_vao *shadow_saved;
    int shadowed;
    struct mgl_joined *joined;

    struct mgl_list *compiling;
    GLuint compiling_name;
    GLenum compile_mode;
    int range_on;
    GLsizei range_length;
    const void *range;
    GLenum range_hint;
    int list_depth;
    GLuint list_base;

    struct mgl_map maps[2][9], attrib_maps[2][MGL_ATTRIBS];

    struct mgl_imaging *imaging;
    struct mgl_attrib edge_flags, indices;
    int vertex_point_size, point_size_known, weight_known;
    struct mgl_select select;
    struct mgl_feedback feedback;
    void *clip_space[2];
    int clip_room[2];
};

static inline void mgl_ffp_changed(struct mgl_ctx *ctx)
{
    if (ctx->ffp) ctx->ffp->key_valid = 0;
}

void mgl_ffp_create(struct mgl_ctx *ctx);
void mgl_ffp_destroy(struct mgl_ctx *ctx);
int mgl_ffp_cap(struct mgl_ctx *ctx, GLenum cap, int on);
int mgl_ffp_is_enabled(struct mgl_ctx *ctx, GLenum cap, GLboolean *out);
int mgl_ffp_get(struct mgl_ctx *ctx, GLenum pname, GLdouble *f, int *count, int *is_int);
struct mgl_program *mgl_ffp_program(struct mgl_ctx *ctx);
char *mgl_ffp_stage_source(struct mgl_ctx *ctx, int stage, const char *other);

size_t mgl_index_capacity(GLenum mode, GLsizei n);
/* Which vertex of a triangle lends it its flat colour: none, the first for a gpu that can only take that one, the first because the
   program asked for it, the last. */
enum { MGL_ORDER_ANY, MGL_ORDER_LAST_FIRST, MGL_ORDER_FIRST, MGL_ORDER_LAST };
size_t mgl_emit_indices(GLenum mode, GLsizei n, GLenum type, const void *src, int64_t bias, int order, uint32_t *out);
#define MGL_PRIMITIVE_FIRST 0x100 /* with a primitive type: flat colours come from the first vertex, as a polygon's do */
MTLPrimitiveType mgl_index_primitive(GLenum mode, int order);

void mgl_imm_flush(struct mgl_ctx *ctx);
void mgl_imm_end_direct(struct mgl_imm *im);
void mgl_imm_left(void);
void mgl_imm_vertex(struct mgl_ctx *ctx, float x, float y, float z, float w);
int mgl_client_arrays_needed(struct mgl_ctx *ctx);
int mgl_client_arrays(struct mgl_ctx *ctx, GLint lo, GLint hi);
int mgl_scattered(struct mgl_ctx *ctx, int64_t lo, int64_t hi, GLsizei count);
GLsizei mgl_pick_vertices(uint32_t *indices, GLsizei count, uint32_t *picks);
int mgl_picked_arrays(struct mgl_ctx *ctx, GLint base, const uint32_t *picks, GLsizei count);
void mgl_client_arrays_done(struct mgl_ctx *ctx);
MTLPrimitiveType mgl_joined_primitive(GLenum mode, int order);
size_t mgl_joined_room(GLenum mode, GLsizei n);
size_t mgl_emit_joined(GLenum mode, GLsizei n, GLenum type, const void *src, int64_t bias, int order, uint32_t *out, size_t before);
enum { MGL_JOIN_REFUSED, MGL_JOINED, MGL_JOIN_NEXT };
int mgl_join_arrays(struct mgl_ctx *ctx, GLenum mode, const GLint *first, const GLsizei *count, GLsizei draws);
int mgl_join_elements(struct mgl_ctx *ctx, GLenum mode, GLsizei count, GLenum type, const void *src, GLint *range);
void mgl_joined_flush(struct mgl_ctx *ctx);
void mgl_multi_draw_elements(GLenum mode, const GLsizei *count, GLenum type, const void *const *indices, GLsizei draws);
void mgl_joined_free(struct mgl_joined *j);
/* 0 for smooth, 1 when the last vertex of a primitive gives its colour, 2 when the first does. */
int mgl_flat_shading(struct mgl_ctx *ctx);
int mgl_vertex_order(struct mgl_ctx *ctx);

const float *mgl_ffp_modelview(struct mgl_ctx *ctx);

void mgl_point_size_attribute(struct mgl_ctx *ctx);
void mgl_weight_attribute(struct mgl_ctx *ctx);
int mgl_attrib_bytes(const struct mgl_attrib *a);
void mgl_shade_setup(struct mgl_ctx *ctx, struct mgl_shading *g);
void mgl_shade(struct mgl_ctx *ctx, const struct mgl_shading *g, const float raw[][4], int colors, struct mgl_shaded *out);
int mgl_shade_program(struct mgl_ctx *ctx, const float raw[][4], struct mgl_shaded *out);
const float *mgl_mvp(struct mgl_ctx *ctx);
void mgl_arrays_readable(struct mgl_ctx *ctx);
void mgl_buffer_readable(struct mgl_ctx *ctx, struct mgl_buffer *b);
int mgl_gpu_writing(struct mgl_ctx *ctx, struct mgl_buffer *b);
GLsizei mgl_indices_left(const struct mgl_buffer *b, uintptr_t offset, GLenum type);
struct mgl_vao *mgl_imm_vao(struct mgl_ctx *ctx, const float *verts, size_t count);
void mgl_fetch_vertex(struct mgl_ctx *ctx, unsigned arrays, GLint i, float raw[][4]);
unsigned mgl_edge_array(GLenum mode);
void mgl_forget_buffer(struct mgl_ffp *f, const struct mgl_buffer *b);
void mgl_feedback_immediate(struct mgl_ctx *ctx);
void mgl_feedback_raster(struct mgl_ctx *ctx);
void mgl_feedback_pixels(struct mgl_ctx *ctx, GLenum token);
void mgl_select_name(struct mgl_ctx *ctx, int op, GLuint name);

unsigned mgl_map_bit(GLenum cap);
void mgl_maps_release(struct mgl_ctx *ctx);
void mgl_list_bitmap(struct mgl_ctx *ctx, const float *args);
void mgl_raster(struct mgl_ctx *ctx, int window, float x, float y, float z, float w);
int mgl_list_record(struct mgl_ctx *ctx, int op, const float *args, int nargs);
enum {
    MGL_OP_BEGIN = 1,
    MGL_OP_END,
    MGL_OP_VERTEX,
    MGL_OP_ATTRIB,
    MGL_OP_BIND_TEXTURE,
    MGL_OP_ENABLE,
    MGL_OP_DISABLE,
    MGL_OP_MATRIX_MODE,
    MGL_OP_LOAD_IDENTITY,
    MGL_OP_LOAD_MATRIX,
    MGL_OP_MULT_MATRIX,
    MGL_OP_PUSH_MATRIX,
    MGL_OP_POP_MATRIX,
    MGL_OP_TEX_ENV,
    MGL_OP_BLEND_FUNC,
    MGL_OP_CALL_LIST,
    MGL_OP_MATERIAL,
    MGL_OP_COLOR_MASK,
    MGL_OP_DEPTH_MASK,
    MGL_OP_SHADE_MODEL,
    MGL_OP_ALPHA_FUNC,
    MGL_OP_LINE_WIDTH,
    MGL_OP_POINT_SIZE,
    MGL_OP_NORMAL3,
    MGL_OP_RASTER,
    MGL_OP_BITMAP,
    MGL_OP_INIT_NAMES,
    MGL_OP_LOAD_NAME,
    MGL_OP_PUSH_NAME,
    MGL_OP_POP_NAME,
    MGL_OP_PASS_THROUGH,
    MGL_OP_SAMPLE_COVERAGE,
    MGL_OP_STENCIL_FACE,
    MGL_OP_CLEAR_INTEGER,
    MGL_OP_POLYGON_STIPPLE,
    MGL_OP_CALL,
    MGL_OP_DRAW,
    MGL_OP_GENERIC,
};

struct mgl_list *mgl_list_pause(struct mgl_ctx *ctx);
void mgl_list_resume(struct mgl_ctx *ctx, struct mgl_list *list);

static inline int mgl_list_compiling(struct mgl_ctx *ctx)
{
    return ctx->listing;
}

struct mgl_store_modes {
    struct mgl_buffer *buffer;
    GLint alignment, row_length, image_height, skip_rows, skip_pixels, skip_images;
    GLboolean swap, lsb;
    int touched;
    void *data;
};

/* A draw in a list, with the vertices it takes from the arrays. */
struct mgl_kept_draw {
    struct mgl_buffer vertices, indices;
    struct mgl_vao vao;
    struct mgl_attrib edge_flags;
    GLenum mode;
    GLsizei count, instances, nverts;
    int indexed;
};

struct mgl_kept_draw *mgl_keep_draw(struct mgl_ctx *ctx, GLint first, GLsizei count, GLenum type, const void *indices);
void mgl_play_draw(struct mgl_ctx *ctx, struct mgl_kept_draw *d);
void mgl_free_draw(struct mgl_kept_draw *d);

struct mgl_runs *mgl_find_runs(const float *words, size_t count);
struct mgl_kept_draw *mgl_listed_draw(const float *words);
size_t mgl_play_run(struct mgl_ctx *ctx, const float *words, struct mgl_runs *runs, size_t *next, size_t i);
void mgl_free_runs(struct mgl_runs *runs);

void mgl_unpack_plainly(struct mgl_ctx *ctx, struct mgl_store_modes *k);
void mgl_unpack_restore(struct mgl_ctx *ctx, struct mgl_store_modes *k);
int mgl_attrib_map_get(struct mgl_ctx *ctx, GLuint index, GLenum pname, float *out);
void mgl_imaging_release(struct mgl_ctx *ctx);
int mgl_imaging_get(struct mgl_ctx *ctx, GLenum pname, double *out);
void mgl_pixel_mode_defaults(struct mgl_pixel_mode *p);
int *mgl_pixel_cap(struct mgl_ctx *ctx, GLenum cap);
int mgl_transfer_sinks(struct mgl_ctx *ctx);
float *mgl_transfer_values(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *pixels, const GLint *from);
void *mgl_keep_image(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLenum format, GLenum *type, const GLvoid *pixels);

/* A call with everything it needs in its arguments, which a list keeps as a block. */
#define MGL_LISTED(ctx, call)                                                                                          \
    if (__builtin_expect((ctx)->listing, 0) && mgl_list_call(ctx, ^{ call; })) return

#endif
