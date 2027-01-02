#ifndef S32_MGL_H
#define S32_MGL_H

#define GL_SILENCE_DEPRECATION
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <OpenGL/gl3.h>
#include <OpenGL/gl3ext.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#include "shader.h"

#ifndef GL_QUADS
#define GL_QUADS 0x0007
#endif
#ifndef GL_BUFFER_OBJECT_APPLE
#define GL_BUFFER_OBJECT_APPLE 0x85B3
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#endif

enum {
    MGL_UNITS = 16,
    MGL_ATTRIBS = 16,
    MGL_DRAW_BUFFERS = 8,
    MGL_UNIFORM_BINDINGS = 36,
    MGL_ATTACHMENTS = MGL_DRAW_BUFFERS + 2,
    MGL_DEPTH = MGL_DRAW_BUFFERS,
    MGL_STENCIL = MGL_DRAW_BUFFERS + 1,
};

struct mgl_cache {
    struct mgl_cache_entry *slots;
    uint32_t capacity, count;
};

id mgl_cache_get(struct mgl_cache *c, const void *key, uint32_t size);
void mgl_cache_put(struct mgl_cache *c, const void *key, uint32_t size, id value);
void mgl_cache_clear(struct mgl_cache *c);
/* for what only these links of programs can use (0 for none), and its removal when one of them is gone */
void mgl_cache_put_for(struct mgl_cache *c, const void *key, uint32_t size, id value, unsigned serial, unsigned other);
void mgl_cache_drop_gone(struct mgl_cache *c);

struct mgl_names {
    uint32_t *keys;
    void **values;
    uint32_t capacity, count;
    uint32_t next;
};

void *mgl_names_get(struct mgl_names *t, uint32_t name);
void mgl_names_put(struct mgl_names *t, uint32_t name, void *value);
void *mgl_names_remove(struct mgl_names *t, uint32_t name);
uint32_t mgl_names_gen(struct mgl_names *t);

#ifndef GL_UNIFORM_BUFFER_EXT
#define GL_MAX_VERTEX_BINDABLE_UNIFORMS_EXT 0x8DE2
#define GL_MAX_FRAGMENT_BINDABLE_UNIFORMS_EXT 0x8DE3
#define GL_MAX_GEOMETRY_BINDABLE_UNIFORMS_EXT 0x8DE4
#define GL_MAX_BINDABLE_UNIFORM_SIZE_EXT 0x8DED
#define GL_UNIFORM_BUFFER_EXT 0x8DEE
#define GL_UNIFORM_BUFFER_BINDING_EXT 0x8DEF
#endif

#ifndef GL_BUFFER_SERIALIZED_MODIFY_APPLE
#define GL_BUFFER_SERIALIZED_MODIFY_APPLE 0x8A12
#endif

struct mgl_buffer {
    uint32_t name;
    id<MTLBuffer> mtl;
    uint8_t *data;
    uint32_t guest;
    uint32_t reserved;
    GLsizeiptr size;
    GLenum usage;
    uint64_t used_serial;
    int mapped;
    uint32_t version;
    void *readbacks;
    GLbitfield map_access;
    GLintptr map_offset;
    GLsizeiptr map_length;
    int created;
    int unserialized;
    int bindable, purgeable;
    uint64_t gpu_write_serial;
    struct { /* as the program's calls so far leave the buffer, which a worker may not have reached yet */
        uint8_t *memory;
        GLsizeiptr size;
        size_t at; /* how far the queue went when the buffer got this memory */
        int mapped, unserialized;
    } told;
};

struct mgl_sampler_params {
    GLenum min_filter, mag_filter, wrap[3];
    GLfloat min_lod, max_lod, lod_bias, anisotropy;
    GLenum compare_mode, compare_func;
    GLfloat border[4];
    GLenum srgb_decode;
};

struct mgl_level {
    GLsizei width, height, depth;
    int defined;
};

/* The stored bytes of levels that a program reads back again and again, as Source does with its fonts and lightmaps. */
struct mgl_kept {
    uint8_t *bytes[16];
    GLsizei width[16], height[16];
    uint8_t reads[16];
    unsigned unread;
};

struct mgl_texture {
    uint32_t name;
    GLenum target;
    GLenum internal;
    MTLPixelFormat format;
    struct mgl_level levels[16];
    GLsizei samples;
    int base_level, max_level;
    GLenum swizzle[4], asked_swizzle[4];
    struct mgl_sampler_params sampler;
    id<MTLSamplerState> sampler_state;
    id<MTLTexture> mtl;
    id<MTLTexture> view;
    id<MTLTexture> twin;
    id<MTLTexture> linear;
    id<MTLTexture> undecoded;
    void *undecoded_of;
    int twin_fresh;
    int needs_views;
    id<MTLTexture> resolve_ring[8];
    int resolve_at[8][2];
    int resolve_count, resolve_last;
    int mtl_levels;
    uint16_t filled[6], empty[6]; /* the levels of each face with a content, and those to clear before their first use */
    int any_empty;
    uint64_t used_serial;
    uint64_t written_serial;
    void *written_by;
    int is_renderbuffer;
    int refs;
    struct {
        int color, depth, stencil;
        GLint level, layer;
        GLfloat value[4];
        GLdouble depth_value;
        GLint stencil_value;
    } clear;
    uint64_t read_pass; /* the last pass that sampled it */
    struct mgl_buffer *buffer;
    GLenum buffer_format;
    id<MTLBuffer> buffer_storage;
    int immutable;
    int created;
    int generate_mipmap;
    GLfloat priority;
    GLenum depth_mode;
    int purgeable;
    GLsizei range_length;
    const void *range;
    GLenum storage_hint;
    struct mgl_kept *kept;
    int drawn; /* the GPU may have written to it, other than by an upload */
    int bare; /* defined without data */
    unsigned writes, written_frame;
    uint32_t written_from; /* what texture unit 0 had then */
    struct mgl_shown *shown; /* another context's surface */
    struct mgl_picture *picture;
};

struct mgl_sampler {
    uint32_t name;
    struct mgl_sampler_params params;
    id<MTLSamplerState> state;
};

struct mgl_attachment {
    struct mgl_texture *texture;
    GLint level, layer;
};

struct mgl_framebuffer {
    int used;
    uint32_t name;
    struct mgl_attachment att[MGL_ATTACHMENTS];
    GLenum draw_buffers[MGL_DRAW_BUFFERS];
    GLenum read_buffer;
    unsigned generation;
};

struct mgl_attrib {
    int enabled;
    struct mgl_buffer *buffer;
    GLint size;
    GLenum type;
    GLboolean normalized, integer;
    GLsizei stride;
    uintptr_t offset;
    GLuint divisor;
};

/* numbers of a type that Metal does not read into a shader's floats */
static inline int mgl_attrib_turned(const struct mgl_attrib *a)
{
    return a->type == GL_DOUBLE || (!a->integer && (a->type == GL_INT || a->type == GL_UNSIGNED_INT));
}

struct mgl_ctx;

/* Every place has an array of the fixed pipeline, as glVertexPointer sets it, and one of glVertexAttribPointer. attribs holds the one
   that is drawn with, and fixed tells for each place which it is. The other ones exist once a program has used both kinds. */
struct mgl_vao {
    uint32_t name;
    uint16_t fixed;
    uint8_t used;
    struct mgl_attrib attribs[MGL_ATTRIBS], *others;
    struct mgl_buffer *elements;
};

struct mgl_attrib *mgl_vao_array(struct mgl_vao *v, unsigned index, int fixed);
const struct mgl_attrib *mgl_vao_kept(const struct mgl_vao *v, unsigned index, int fixed);
void mgl_vao_choose(struct mgl_ctx *ctx);
unsigned mgl_arrays_read(struct mgl_ctx *ctx); /* a bit for each; the others may point nowhere */

struct mgl_shader {
    uint32_t name;
    GLenum type;
    char *source;
    int compiled, counted;
    char *log;
    int deleted, attached;
};

struct mgl_uniform_loc {
    int uniform;
    int element;
};

enum { MGL_CLIP_BUFFER = 12, MGL_POINT_BUFFER = 13, MGL_CAPTURE_BUFFER = 14, MGL_COVERAGE_BUFFER = 30, MGL_STIPPLE_BUFFER = 29 };

/* What a draw has to look at before it can go to Metal directly. */
enum { MGL_DETOUR_MODE = 1, MGL_DETOUR_FRAGMENT = 2, MGL_DETOUR_TRANSFORM = 4, MGL_DETOUR_POINTS = 8, MGL_DETOUR_LIST = 16, MGL_DETOUR_SKIP = 32, MGL_DETOUR_LINES = 64 };

/* Of the depth textures it compares with: references that go past 1 stay there for formats of floats, and what GL_DEPTH_TEXTURE_MODE
   makes of the results. */
enum { MGL_FRAGMENT_DEPTH_FREE = 1 << 12, MGL_FRAGMENT_DEPTH_ALPHA = 1 << 13, MGL_FRAGMENT_DEPTH_INTENSITY = 1 << 14 };
/* What a fragment function does on top of its program's; the logic op is in the four bits from MGL_FRAGMENT_OP,
   the texture units that get the coordinates of a point sprite in the eight from MGL_FRAGMENT_COORDS. */
enum { MGL_FRAGMENT_STIPPLE = 1, MGL_FRAGMENT_LOGIC = 2, MGL_FRAGMENT_ROUND = 4, MGL_FRAGMENT_LINE = 8, MGL_FRAGMENT_TWO_SIDE = 16, MGL_FRAGMENT_FLIP = 32, MGL_FRAGMENT_FLAT = 64,
       MGL_FRAGMENT_OP = 8, MGL_FRAGMENT_COORDS = 16 };
enum { MGL_KIND_POINT, MGL_KIND_LINE, MGL_KIND_POLYGON };

enum { MGL_TRANSFORM_BINDINGS = 4 };

struct mgl_capture {
    id<MTLFunction> function;
    int count;
    struct mgl_capture_output {
        char *name;
        char kind;
        int components, element;
    } *outputs;
};

/* Which coordinates clip planes are held against; the planes are in eye space for MGL_CLIP_EYE. */
enum { MGL_CLIP_NONE = 1, MGL_CLIP_VERTEX, MGL_CLIP_POSITION, MGL_CLIP_EYE };

struct mgl_program {
    uint32_t name;
    char title[48]; /* for the log */
    struct mgl_shader *shaders[32];
    int nshaders;
    int linked, counted, drawn;
    int made[MGL_STAGES], shadows;
    unsigned varyings;
    char *log;
    int deleted, in_use;
    int separable;
    struct mgl_sl_binding *attrib_binds;
    int nattrib_binds;
    struct mgl_sl_binding *frag_binds;
    int nfrag_binds;
    struct mgl_sl_program sl;
    id<MTLFunction> functions[MGL_STAGES];
    struct mgl_build *builds[MGL_STAGES]; /* what makes the functions that are still missing */
    _Atomic int building;
    id<MTLLibrary> fragment_library, no_depth_library;
    id<MTLFunction> alpha_function, no_depth_functions[2];
    struct {
        uint64_t key;
        id<MTLFunction> function;
        int back[2];
    } broadcast[16];
    int nbroadcast;
    uint8_t *defaults[MGL_STAGES];
    int defaults_dirty[MGL_STAGES];
    uint32_t defaults_version[MGL_STAGES];
    GLint *sampler_units;
    GLuint block_bindings[64];
    GLuint *bindables;
    struct mgl_uniform_loc *locations;
    int nlocations;
    int nlocated, nvisible;
    int *sampled, nsampled; /* the uniforms that are samplers */
    int *first_location;    /* of each located uniform */
    int *names;             /* a hash table of the uniforms' names: 1 + uniform, or 0 */
    unsigned names_size;
    struct {
        int uniform, builtin, index;
    } *builtins;
    int nbuiltins, nmatrices, ncomputed; /* first the matrices, then what is computed, then what is only copied */
    uint64_t matrices_filled;            /* as mgl_matrix_serial was then */
    struct mgl_builtin_copy {
        uint32_t from, to;
        uint8_t stage, size;
    } *copies;
    int ncopies;
    int counts; /* it reads gl_VertexID or gl_PrimitiveID */
    unsigned serial;
    unsigned arrays_serial; /* what serial was when these were found out, plus 1 */
    uint16_t arrays_read, arrays_fixed;
    struct mgl_capture *capture;
    id<MTLFunction> points;
    struct mgl_lines *lines;
    int clip_from;
    struct mgl_clipped {
        char *text;
        struct mgl_build *build;
        id<MTLFunction> function, points;
        struct mgl_lines *lines;
    } clipped[2];
    int writes_point_size;
    char **transform_names;
    int transform_count;
    GLenum transform_mode;
    struct mgl_transform_link *transform;
};

struct mgl_pipeline_obj {
    uint32_t name;
    struct mgl_program *stages[MGL_STAGES];
    struct mgl_program *control, *evaluation;
    struct mgl_program *active;
};

struct mgl_query {
    uint32_t name;
    GLenum target;
    int active;
    uint64_t serial;
    uint32_t slots[16];
    int nslots;
    uint64_t value;
    int ready;
};

struct mgl_sync {
    uint64_t serial;
};

enum { MGL_AHEAD_CONTEXTS = 16 };

/* 0 for the first vertex, 1 for the last, as in OpenGL. The public headers lack it. */
@protocol S32ProvokingVertex
- (void)setProvokingVertexMode:(NSUInteger)mode;
@end

struct mgl_share {
    pthread_mutex_t lock;
    int refs;
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    int last_vertex; /* the gpu can take a triangle's flat values from its last vertex */
    struct mgl_names buffers, textures, samplers, programs, shaders, renderbuffers, arb_programs, lists;
    uint32_t lists_end;
    uint32_t next_object;
    int clip_begun[2];
    _Atomic unsigned buffer_deletes;
    uint32_t *leaving; /* buffers that the program has deleted and a worker hasn't yet */
    _Atomic uint32_t nleaving;
    pthread_mutex_t updates;
    pthread_mutex_t ahead_lock;
    struct mgl_exec *ahead[MGL_AHEAD_CONTEXTS]; /* the contexts that record (ahead.m) */
    _Atomic int nahead;
    struct mgl_ctx *_Atomic updating; /* the context whose queue may hold updates of textures */
    struct mgl_ctx *_Atomic presenter; /* the context that presented last */
};

struct mgl_blend {
    int enabled;
    GLenum eq_rgb, eq_alpha, src_rgb, dst_rgb, src_alpha, dst_alpha;
    uint8_t mask;
};

struct mgl_stencil_face {
    GLenum func, fail, zfail, zpass;
    GLint ref;
    GLuint mask, writemask;
};

struct mgl_pass_target {
    struct mgl_texture *texture;
    GLint level, layer;
};

struct mgl_ffp;
struct mgl_stream;

enum { MGL_AUX0 = 0x0409, MGL_AUX3 = 0x040C }; /* GL_AUX0, not in the core headers */

struct mgl_ctx {
    struct mgl_share *share;
    id<MTLDevice> device;
    int core;
    GLenum error;

    struct mgl_names framebuffers, vaos, queries;
    struct mgl_vao default_vao;
    struct mgl_vao *vao;
    struct mgl_framebuffer default_fb;
    struct mgl_framebuffer *draw_fb, *read_fb;
    struct mgl_buffer *array_buffer, *uniform_buffer, *pack_buffer, *unpack_buffer, *copy_read, *copy_write, *bindable_buffer,
        *texture_buffer;
    struct {
        struct mgl_buffer *buffer;
        GLintptr offset;
        GLsizeiptr size;
    } ubo[MGL_UNIFORM_BINDINGS];
    GLuint active_unit;
    struct mgl_texture *units[MGL_UNITS][8], *unnamed[8], *proxies[8];
    struct mgl_sampler *unit_samplers[MGL_UNITS];
    struct mgl_texture *renderbuffer;
    struct mgl_program *program;
    struct mgl_names pipeline_objs;
    struct mgl_pipeline_obj *pipeline_obj;
    struct mgl_arb *arb;
    int arb_enabled[MGL_STAGES], vertex_two_side, polygon_offset_point, depth_bounds_test, alpha_variant;
    struct mgl_program *last_stages[MGL_STAGES];
    struct mgl_query *active_query[4];

    GLint viewport[4];
    GLdouble depth_range[2], depth_bounds[2];
    GLint scissor[4];
    int scissor_test, cull, depth_test, stencil_test, polygon_offset_fill, polygon_offset_line, sample_alpha,
        multisample, depth_clamp, rasterizer_discard, framebuffer_srgb, primitive_restart, dither, sample_mask_on,
        program_point_size, line_smooth, polygon_smooth;
    GLenum cull_face, front_face, polygon_mode, polygon_mode_back, depth_func, provoking;
    int first_vertex; /* for the draw at hand, whatever provoking says */
    unsigned *depth_use;
    int shape;
    int texture_barrier;
    GLboolean depth_mask;
    int clamp_vertex_color;
    GLenum clamp_color[3]; /* as asked for: vertices, fragments, reading */
    GLfloat polygon_factor, polygon_units, line_width, point_size;
    GLuint sample_mask;
    struct mgl_blend blend[MGL_DRAW_BUFFERS];
    GLfloat blend_color[4];
    struct mgl_stencil_face stencil[3];
    int stencil_two_side, stencil_back;
    GLenum active_stencil_face;
    int sample_coverage, sample_alpha_one;
    GLfloat coverage_value;
    GLboolean coverage_invert;
    GLfloat clear_color[4];
    GLint clear_integer[4];
    int clear_is_integer;
    GLdouble clear_depth;
    GLint clear_stencil;
    GLint pack_alignment, unpack_alignment, unpack_row_length, unpack_image_height, unpack_skip_rows,
        unpack_skip_pixels, unpack_skip_images, pack_row_length, pack_skip_rows, pack_skip_pixels, pack_image_height, pack_skip_images;
    GLboolean pack_swap, unpack_swap, pack_lsb, unpack_lsb, unpack_client_storage;
    GLuint primitive_restart_index;
    GLfloat current_attrib[MGL_ATTRIBS + 1][4];
    struct {
        int bits;
        GLfloat clear[4];
        id<MTLTexture> now, next;
        id<MTLComputePipelineState> kernel;
        id<MTLFunction> give;
    } accum;
    GLenum render_mode;
    unsigned detour;
    int listing, conditional;
    struct mgl_transform {
        int mode;
        struct mgl_buffer *buffer;
        struct {
            struct mgl_buffer *buffer;
            GLintptr offset;
            GLsizeiptr size;
        } bindings[MGL_TRANSFORM_BINDINGS];
        size_t used[MGL_TRANSFORM_BINDINGS];
    } transform;
    int transfer_touched;
    id<MTLFunction> value_quads[4], blit_quads[4];
    struct mgl_program *depth_program;
    unsigned fragment_variant, depth_variant;
    int points_variant, lines_variant, logic_on;
    int clip_form;
    float clip_planes[12][4];
    GLenum logic_op;
    unsigned begin_layout;

    id<MTLCommandBuffer> cmd;
    id<MTLRenderCommandEncoder> enc;
    id<MTLBlitCommandEncoder> blit;
    id<MTLCommandBuffer> upload_cmd;
    id<MTLBlitCommandEncoder> upload_blit;
    struct mgl_exec *exec;
    struct mgl_exec *ahead_exec; /* exec while new pipelines keep coming (ahead.m) */
    int ahead_wanted;
    unsigned ahead_last; /* the frame with the last new pipeline */
    uint64_t ahead_serial;
    struct mgl_exec *worker;
    unsigned deferred_store, resolve_now;
    uint64_t pass_id;
    struct mgl_texture *pass_resolve[8];
    struct mgl_chain {
        struct mgl_texture *texture, *scratch;
        uint32_t texture_name, scratch_name;
        int level, layer, width, height;
    } chain, chain_learned[4];
    unsigned chain_next;
    struct mgl_ds_clear {
        int depth, stencil;
        GLdouble depth_value;
        GLint stencil_value;
    } tail, known;
    int pass_depth, pass_stencil;
    char gpu_label[1024];
    unsigned gpu_label_len, gpu_index;
    int worker_off;
    int tied; /* by a surface and a texture that shows it, to another context */
    struct mgl_shown *shown;
    uint32_t sh_array, sh_vao, sh_element;
    int sh_element_known;
    uint64_t sh_client, sh_enabled;
    uint32_t sh_client_unit;
    uint32_t sh_vaos[32][2];
    unsigned sh_nvaos, sh_syncs, sh_heavy;
    unsigned w_rest, w_rests; /* frames until calls go to the worker again, and how long it was last time */
    void *w_layer;
    int w_size[3];
    _Atomic uint32_t w_presents_done;
    uint32_t w_presents;
    int32_t sh_alignment, sh_row_length, sh_skip_rows, sh_skip_pixels, sh_skip_images; /* how the program's pixels lie in its memory */
    uint32_t sh_uniform, sh_pack, sh_unpack, sh_copy_read, sh_copy_write, sh_texture;
    struct mgl_buffer *w_buffer; /* the last one looked up by name */
    uint32_t w_buffer_name;
    unsigned w_buffer_deletes;
    uint64_t serial;
    uint64_t completed;
    id<MTLSharedEvent> event;
    void *targets;
    int pass_width, pass_height;
    int pass_open;
    int pass_draws;
    id<MTLTexture> dbg_color[MGL_DRAW_BUFFERS], dbg_depth;
    char dbg_label[512];
    char dbg_targets[128];
    unsigned pass_dirty;
    int srgb_late;
    struct {
        int pending;
        GLfloat color[MGL_DRAW_BUFFERS][4];
        unsigned color_mask;
        GLdouble depth;
        GLint stencil;
        int has_depth, has_stencil;
    } load;
    id<MTLRenderPipelineState> bound_pipeline;
    struct {
        id tex[MGL_STAGES][32];
        id samp[MGL_STAGES][16];
        id vbuf[32];
        NSUInteger voff[32];
        struct {
            const void *owner;
            uint64_t version;
            intptr_t offset, size;
        } bytes[MGL_STAGES][32];
    } bound;
    id<MTLDepthStencilState> bound_ds;
    unsigned dirty;
    struct mgl_cache pipe_cache, ds_cache;
    unsigned pipes_checked; /* how many links were gone when pipe_cache was last looked through */
    id<MTLBuffer> visibility;
    uint32_t visibility_next;
    int visibility_on;
    int flush_soon;
    int cmd_draws;
    uint32_t visibility_slot;
    struct mgl_query **pending_queries;
    int npending_queries, cap_pending_queries;

    id<MTLTexture> fb0_color, fb0_depth; /* the back buffer, or the only one; the depth buffer has as many samples as the drawing */
    id<MTLTexture> fb0_other[5]; /* the front buffer of a program with two, and its auxiliary ones, each made when first used */
    id<MTLTexture> fb0_ms, fb0_other_ms[5]; /* what antialiased drawing goes to; each pass ends with its pixels in the ones above */
    id<MTLTexture> fb0_depth_plain;
    id<MTLTexture> blit_copy[2]; /* a color and a depth picture on their way from one framebuffer to another */
    id<MTLBuffer> blit_values[2];
    int fb0_ms_stale[6];
    int front_drawn, front_shown, front_idle, aux_buffers, shown_sharp;
    int fb0_width, fb0_height;
    int fb0_samples;
    int fb0_has_depth, fb0_has_stencil;
    int fb0_drawn, showing; /* a frame begun in one size is shown before the next size counts */
    int whole[2], cut_height, drew_whole, drew_cut, draws_whole;
    int surface_pending, surface_w, surface_h, surface_depth, surface_stencil, surface_samples;
    int full_view; /* a new view: the viewport and scissor box become all of it */
    MTLPixelFormat fb0_depth_format;
    void *layer;
    int swap_interval;
    unsigned frames;
    uint64_t frame_serial[8];
    struct mgl_presenter *presenter;
    const void *presented_layer; /* only compared */
    int presented_later; /* the last picture handed over went by way of the presenter, which still has it */
    id<MTLTexture> fine; /* the picture as it was before a last blit shrank it to the points of a Retina window */
    int fine_shown, fine_limit[2];

    struct mgl_buffer *ring;
    struct mgl_ffp *ffp;
    struct mgl_stream *stream, *transient;
    struct mgl_storage *storage;
    unsigned targets_serial;
    struct {
        const struct mgl_program *program;
        unsigned serial, targets, clears;
    } untwinned; /* the program whose textures were found to need nothing before a draw */
    struct mgl_texture *pixels;
    void *pipeline_memo;
    int imm_pending; /* one of MGL_PENDING_ */
    int single_buffered;
    uint8_t *scratch;
    size_t scratch_size;
    id<MTLRenderPipelineState> clear_pipelines[8];
};

extern __thread struct mgl_ctx *mgl_current;

static inline void mgl_texture_wrote(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    t->written_serial = ctx->serial;
    t->written_by = ctx;
}

static inline void mgl_texture_drawn(struct mgl_ctx *ctx, struct mgl_texture *t)
{
    const struct mgl_texture *from = ctx->units[0][1];
    t->drawn = 1;
    ++t->writes;
    t->written_frame = ctx->frames;
    t->written_from = from && from != t ? from->name : 0;
    mgl_texture_wrote(ctx, t);
}

static inline int mgl_w_on(void)
{
    struct mgl_ctx *ctx = mgl_current;
    return ctx && ctx->worker && !ctx->worker_off;
}
void mgl_w_start(struct mgl_ctx *ctx);
void mgl_w_leave(struct mgl_ctx *ctx, const char *why);
struct gcall;
typedef void (*mgl_w_fn)(struct gcall *c, const void *data);
void mgl_w_put(mgl_w_fn fn, struct gcall *c, int nargs, const void *data, size_t size);
void mgl_w_put_in(struct mgl_ctx *ctx, mgl_w_fn fn, struct gcall *c, int nargs, const void *data, size_t size);
void mgl_w_note_buffer(uint32_t target, uint32_t name);
void mgl_w_note_indexed(uint32_t target, uint32_t index, uint32_t name);
void mgl_w_note_serial(uint32_t target, uint32_t pname, uint32_t value);
void mgl_w_note_arrays(struct mgl_ctx *ctx);
int mgl_w_pack_ok(void);
int mgl_w_unpack_ok(uint32_t pointer);
size_t mgl_w_texels(struct mgl_ctx *ctx, uint32_t w, uint32_t h, uint32_t format, uint32_t type, uint32_t pointer);
void mgl_w_note_store(uint32_t pname, int32_t value);
void mgl_w_take_updates(struct mgl_ctx *ctx, struct mgl_ctx *next);
/* on the program's threads only: before a call uses a texture that another context of the group may still have to update */
static inline void mgl_w_others(struct mgl_ctx *ctx)
{
    struct mgl_ctx *other = ctx ? atomic_load_explicit(&ctx->share->updating, memory_order_acquire) : NULL;
    if (__builtin_expect(other && other != ctx, 0)) mgl_w_take_updates(ctx, NULL);
}
void mgl_w_updated(struct mgl_ctx *ctx);
void mgl_w_leaves(struct mgl_ctx *ctx);
void mgl_w_note_vao(uint32_t name);
int mgl_w_elements_ok(void);
int mgl_w_array_ok(uint32_t index, uint32_t pointer);
void mgl_w_note_enable(uint32_t index, int on);
int mgl_w_draw_ok(void);
void mgl_w_note_client_unit(uint32_t unit);
enum { MGL_W_FIXED = 32 }; /* where the arrays of the fixed pipeline start in sh_client and sh_enabled */
uint32_t mgl_w_texcoord_index(void);
void mgl_w_note_client_state(uint32_t cap, int on);
void mgl_w_drain(struct mgl_ctx *ctx);
void mgl_w_refresh(struct mgl_ctx *ctx);
void mgl_w_forget_buffers(struct mgl_ctx *ctx, uint32_t n, const uint32_t *names);
void mgl_w_buffers_left(struct mgl_ctx *ctx, uint32_t n, const uint32_t *names);
void mgl_w_frame(struct mgl_ctx *ctx);
void mgl_w_kick(struct mgl_ctx *ctx);
size_t mgl_w_written(struct mgl_ctx *ctx);
uint32_t mgl_w_bound(struct mgl_ctx *ctx, uint32_t target);
struct mgl_buffer *mgl_w_buffer(struct mgl_ctx *ctx, uint32_t target);
void mgl_w_storage(struct mgl_ctx *ctx);
struct mgl_buffer *mgl_buffer_made(struct mgl_ctx *ctx, GLuint name);
void *mgl_w_new_storage(struct mgl_ctx *ctx, GLsizeiptr size, void **memory);
void mgl_w_give_storage(struct mgl_ctx *ctx, GLenum target, GLsizeiptr size, GLenum usage, void *storage);
void mgl_w_map(struct mgl_ctx *ctx, GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access);
void mgl_w_unmap(struct mgl_ctx *ctx, GLenum target);
void mgl_w_wait(struct mgl_ctx *ctx, _Atomic uint32_t *count, uint32_t least);
int mgl_gpu_passes(void);
void mgl_gpu_note(struct mgl_ctx *ctx, const char *format, ...) __attribute__((format(printf, 2, 3)));

enum { MGL_USE_TEXTURE, MGL_USE_COPY, MGL_USE_TARGET, MGL_USE_TWIN, MGL_USE_ERROR };
void mgl_use(int kind, const char *where, unsigned a, unsigned b); /* counts for the last lines of the log */

static inline void mgl_error_in(struct mgl_ctx *ctx, GLenum error, const char *where)
{
    if (!ctx->error) ctx->error = error;
    mgl_use(MGL_USE_ERROR, where, error, 0);
}
#define mgl_error(ctx, error) mgl_error_in(ctx, error, __func__)

/* where the scissor ends: at the largest number for one that reaches past it */
static inline int mgl_scissor_end(const struct mgl_ctx *ctx, int axis)
{
    int64_t end = (int64_t)ctx->scissor[axis] + ctx->scissor[axis + 2];
    return end > INT32_MAX ? INT32_MAX : (int)end;
}

int mgl_list_call(struct mgl_ctx *ctx, void (^call)(void));
void mgl_share_lists_release(struct mgl_share *share);

/* A call that goes into the display list being made, with everything it needs in its arguments. */
#define MGL_LISTS(call)                                                                                                \
    do {                                                                                                               \
        struct mgl_ctx *lister = mgl_current;                                                                          \
        if (lister && __builtin_expect(lister->listing, 0)) {                                                          \
            mgl_list_call(lister, ^{ call; });                                                                         \
            return;                                                                                                    \
        }                                                                                                              \
    } while (0)

/* The same for a call that reads memory, which the list keeps a copy of: call uses kept for it. */
#define MGL_LISTS_COPY(from, size, call)                                                                               \
    do {                                                                                                               \
        struct mgl_ctx *lister = mgl_current;                                                                          \
        if (lister && __builtin_expect(lister->listing, 0)) {                                                          \
            NSData *copy = [[NSData alloc] initWithBytes:(from) length:(NSUInteger)(size)];                            \
            mgl_list_call(lister, ^{ const void *kept = copy.bytes; call; });                                          \
            [copy release];                                                                                            \
            return;                                                                                                    \
        }                                                                                                              \
    } while (0)

enum {
    MGL_DIRTY_PIPELINE = 1u << 0,
    MGL_DIRTY_DEPTH = 1u << 1,
    MGL_DIRTY_VIEWPORT = 1u << 2,
    MGL_DIRTY_SCISSOR = 1u << 3,
    MGL_DIRTY_RASTER = 1u << 4,
    MGL_DIRTY_VERTEX = 1u << 5,
    MGL_DIRTY_TEXTURES = 1u << 6,
    MGL_DIRTY_UNIFORMS = 1u << 7,
    MGL_DIRTY_STENCIL_REF = 1u << 8,
    MGL_DIRTY_BLEND_COLOR = 1u << 9,
    MGL_DIRTY_CURRENT = 1u << 10,
    MGL_DIRTY_ALL = 0xffffffffu,
};

struct mgl_ctx *mgl_context_create(struct mgl_ctx *share, int core);
void mgl_context_destroy(struct mgl_ctx *ctx);
void mgl_attach_offscreen(struct mgl_ctx *ctx, int width, int height, int depth_bits, int stencil_bits,
                          int samples);
void mgl_present(struct mgl_ctx *ctx);
void mgl_apply_surface(struct mgl_ctx *ctx);
void mgl_fill_view(struct mgl_ctx *ctx);
void mgl_flush(struct mgl_ctx *ctx);
void mgl_hand_over(struct mgl_ctx *ctx);
void mgl_finish(struct mgl_ctx *ctx);
void mgl_wait_serial(struct mgl_ctx *ctx, uint64_t serial);
int mgl_serial_done(struct mgl_ctx *ctx, uint64_t serial);
void mgl_end_pass(struct mgl_ctx *ctx);
id<MTLBlitCommandEncoder> mgl_blit_encoder_from(struct mgl_ctx *ctx, const char *from);
#define mgl_blit_encoder(ctx) mgl_blit_encoder_from(ctx, __func__)
id<MTLBlitCommandEncoder> mgl_upload_encoder(struct mgl_ctx *ctx);
int mgl_pass_ahead(struct mgl_ctx *ctx, MTLRenderPassDescriptor *d);
int mgl_upload_inline(void);
id<MTLCommandBuffer> mgl_command_buffer(struct mgl_ctx *ctx);
id<MTLBuffer> mgl_transient(struct mgl_ctx *ctx, const void *bytes, NSUInteger size, NSUInteger *offset);
struct mgl_program *mgl_uniform_program(struct mgl_ctx *ctx);
int mgl_read_fb0(struct mgl_ctx *ctx, int x, int y, int w, int h, uint8_t *rgba);

struct mgl_buffer *mgl_bound_buffer(struct mgl_ctx *ctx, GLenum target);
void mgl_buffer_storage(struct mgl_ctx *ctx, struct mgl_buffer *b, GLsizeiptr size);
void mgl_buffer_resolve(struct mgl_ctx *ctx, struct mgl_buffer *b, int keep);
uint32_t mgl_guest_pointer(const void *host);

struct mgl_texture *mgl_texture_object(struct mgl_ctx *ctx, GLenum target);
void mgl_texture_realize(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_texture_allow_views(struct mgl_ctx *ctx, struct mgl_texture *t);
id<MTLSamplerState> mgl_sampler_state(struct mgl_ctx *ctx, const struct mgl_sampler_params *p);
void mgl_sampler_defaults(struct mgl_sampler_params *p, GLenum target);
MTLPixelFormat mgl_pixel_format(GLenum internal);
void mgl_copy_by_hand(struct mgl_ctx *ctx, GLenum target, GLint level, GLint xoff, GLint yoff, GLint zoff, GLint x, GLint y, GLsizei w, GLsizei h,
                      GLenum format);
int mgl_format_is_depth(MTLPixelFormat f);
int mgl_format_has_stencil(MTLPixelFormat f);
int mgl_target_slot(GLenum target);
struct mgl_texture *mgl_new_texture(struct mgl_ctx *ctx, uint32_t name, GLenum target);
void mgl_release_texture(struct mgl_ctx *ctx, struct mgl_texture *t);
int mgl_texture_complete(struct mgl_texture *t);
struct mgl_texture *mgl_define_image(struct mgl_ctx *ctx, GLenum target, GLenum internal, GLsizei w, GLsizei h);
void mgl_texture_channels(struct mgl_texture *t);
void mgl_textures_changed(void);
extern int mgl_ties; /* whether any context was ever tied */
void *s32_mgl_sync(void);
void mgl_texture_follow(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_texture_unfollow(struct mgl_ctx *ctx, struct mgl_texture *t);
int mgl_surface_texture(struct mgl_ctx *ctx, GLenum target, GLenum internal, struct mgl_ctx *surface);
void mgl_tied_swap(struct mgl_ctx *ctx);
void mgl_shown_draw(struct mgl_ctx *ctx);
void mgl_shown_ready(struct mgl_ctx *ctx);
void mgl_shown_release(struct mgl_shown *s);
void mgl_texture_retire(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_texture_retire_metal(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_target_renewed(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_drop_targets(struct mgl_ctx *ctx);
struct mgl_texture *mgl_renderbuffer(struct mgl_ctx *ctx, GLuint name);
int mgl_pixel_size(GLenum format, GLenum type);
MTLCompareFunction mgl_compare(GLenum f);
void mgl_collect_storage(struct mgl_ctx *ctx);
void mgl_drop_storage(struct mgl_ctx *ctx);
void mgl_capture_limits(int core);

struct mgl_framebuffer *mgl_framebuffer_for(struct mgl_ctx *ctx, GLenum target);
GLenum mgl_framebuffer_status(struct mgl_ctx *ctx, struct mgl_framebuffer *fb);
void mgl_framebuffer_changed(struct mgl_ctx *ctx, struct mgl_framebuffer *fb);
int mgl_fb_size(struct mgl_ctx *ctx, struct mgl_framebuffer *fb, int *w, int *h);
struct mgl_attachment *mgl_fb_color(struct mgl_ctx *ctx, struct mgl_framebuffer *fb, GLenum buffer);
id<MTLTexture> mgl_attachment_texture(struct mgl_ctx *ctx, const struct mgl_attachment *a);

void mgl_program_release(struct mgl_ctx *ctx, struct mgl_program *p);
void mgl_shader_release(struct mgl_ctx *ctx, struct mgl_shader *s);

void mgl_draw_prepare(struct mgl_ctx *ctx);
int mgl_draw_ready(struct mgl_ctx *ctx);
int mgl_draw_samples(struct mgl_ctx *ctx);
void mgl_draw_again(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *src, GLsizei instances);
struct mgl_program *mgl_vertex_stage(struct mgl_ctx *ctx);
struct mgl_program *mgl_vertex_translated(struct mgl_ctx *ctx); /* the same, perhaps before Metal has compiled it */
int mgl_draw_counts(struct mgl_ctx *ctx);
int mgl_lines_draw(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances);
id<MTLFunction> mgl_program_line_function(struct mgl_ctx *ctx, struct mgl_program *p);
void mgl_lines_free(struct mgl_lines *l);
void mgl_ensure_pass(struct mgl_ctx *ctx);
void mgl_note_texture_use(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_texture_flush_clear(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_pass_finish(struct mgl_ctx *ctx);
void mgl_note_buffer_use(struct mgl_ctx *ctx, struct mgl_buffer *b);
void mgl_texture_written(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_texture_forget(struct mgl_texture *t);
void mgl_query_resolve(struct mgl_ctx *ctx, struct mgl_query *q, int wait);
void mgl_query_continue(struct mgl_ctx *ctx, struct mgl_query *q);
void mgl_queries_frame(struct mgl_ctx *ctx);
void mgl_reset_state(struct mgl_ctx *ctx);

void *mgl_stream_alloc(struct mgl_ctx *ctx, size_t size, struct mgl_buffer **buffer, size_t *offset);
void *mgl_stream_extend(struct mgl_ctx *ctx, struct mgl_buffer *buffer, size_t end, size_t more);
void mgl_stream_release(struct mgl_ctx *ctx);
void mgl_feedback_draw(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances);
void mgl_list_draw(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances);
int mgl_draw_indexed(struct mgl_ctx *ctx, MTLPrimitiveType prim, struct mgl_buffer *ib, size_t offset, size_t count);

/* ALONE: nothing waits, but the last call was a draw that the next one could have joined. */
enum { MGL_PENDING_PRIMITIVES = 1, MGL_PENDING_JOINED = 2, MGL_PENDING_ALONE = 3 };

static inline void mgl_imm_sync(void)
{
    extern void mgl_imm_flush(struct mgl_ctx *ctx);
    struct mgl_ctx *ctx = mgl_current;
    if (ctx && ctx->imm_pending) mgl_imm_flush(ctx);
}

/* Before a draw that may still join those that wait. */
static inline void mgl_draw_sync(void)
{
    extern void mgl_imm_flush(struct mgl_ctx *ctx);
    struct mgl_ctx *ctx = mgl_current;
    if (ctx && ctx->imm_pending == MGL_PENDING_PRIMITIVES) mgl_imm_flush(ctx);
}

/* The detours that polygons have to take: smooth or wide lines only matter to them as outlines. */
static inline unsigned mgl_polygon_detour(const struct mgl_ctx *ctx)
{
    unsigned lines = ctx->polygon_mode == GL_FILL && ctx->polygon_mode_back == GL_FILL ? 0 : MGL_DETOUR_LINES;
    return ctx->detour & (MGL_DETOUR_MODE | MGL_DETOUR_TRANSFORM | MGL_DETOUR_LIST | MGL_DETOUR_SKIP | lines);
}
struct mgl_program *mgl_draw_program(struct mgl_ctx *ctx);
struct mgl_program *mgl_program_named(struct mgl_ctx *ctx, GLuint name);
struct mgl_buffer *mgl_buffer_named(struct mgl_ctx *ctx, GLuint name);
int mgl_bindables_ready(struct mgl_ctx *ctx, struct mgl_program *p);
uint32_t mgl_index_at(const void *src, GLenum type, GLsizei k);
void mgl_index_range(const void *src, GLenum type, GLsizei count, GLint *lo, GLint *hi);
char *mgl_transform_link(struct mgl_ctx *ctx, struct mgl_program *p, const char *source);
void mgl_transform_unlink(struct mgl_program *p);
void mgl_transform_release(struct mgl_program *p);
int mgl_transform_program_get(struct mgl_program *p, GLenum pname, GLint *out);
void mgl_transform_query(struct mgl_ctx *ctx);
void mgl_transform_bind(struct mgl_ctx *ctx, GLuint index, struct mgl_buffer *b, GLintptr offset, GLsizeiptr size);
int mgl_transform_get(struct mgl_ctx *ctx, GLenum pname, GLuint index, int indexed, GLint *out);
int mgl_transform_draw(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *indices, GLsizei instances);
id<MTLFunction> mgl_compile_msl(struct mgl_ctx *ctx, const char *msl);
NSOperationQueue *mgl_builders(void);
struct mgl_build *mgl_build_new(id<MTLDevice> device, const char *msl, int stage, const char *program);
struct mgl_build *mgl_build_share(struct mgl_build *b);
struct mgl_build *mgl_build_begin(id<MTLDevice> device, const char *msl, int stage, const char *program);
id<MTLLibrary> mgl_build_finish(struct mgl_build *b, char **log);
void mgl_build_drop(struct mgl_build *b);
id<MTLLibrary> mgl_library(id<MTLDevice> device, const char *msl, const char *name, char **log);
char *mgl_program_fragment_text(struct mgl_program *p, int no_depth, unsigned broadcast, int coverage, unsigned variant, struct mgl_program *vp);
int mgl_ahead_on(struct mgl_ctx *ctx);
id mgl_ahead_begin(struct mgl_ctx *ctx, MTLRenderPipelineDescriptor *d, struct mgl_program *p, struct mgl_program *fp, const char *fragment_text,
                   int alpha_test);
int mgl_ahead_is(id cached);
int mgl_ahead_done(id cached);
id<MTLRenderPipelineState> mgl_ahead_state(id cached);
void mgl_ahead_created(struct mgl_ctx *ctx);
void mgl_ahead_others(struct mgl_ctx *ctx);
void mgl_ahead_leave(struct mgl_ctx *ctx);
int mgl_ahead_starts(struct mgl_ctx *ctx);
void mgl_ahead_frame(struct mgl_ctx *ctx);
void mgl_program_finish(struct mgl_program *p);
struct mgl_build *mgl_program_stage(struct mgl_program *p, int stage, id<MTLFunction> *function, id<MTLLibrary> *library);
uint8_t *mgl_read_texels(struct mgl_ctx *ctx, id<MTLTexture> src, int level, int slice, GLint x, GLint y, GLsizei w, GLsizei h, size_t *row);
int mgl_texel_bytes(MTLPixelFormat f);
int mgl_format_compressed(MTLPixelFormat f);
const struct mgl_capture *mgl_program_capture(struct mgl_ctx *ctx, struct mgl_program *p);
id<MTLFunction> mgl_program_points(struct mgl_ctx *ctx, struct mgl_program *p);
int mgl_program_writes_point_size(struct mgl_program *p);
char *mgl_fragment_text(const char *msl, int samples, unsigned variant, const int back[2]);
void mgl_back_colors(const char *vertex, int back[2]);
const uint8_t *mgl_unpack_source(struct mgl_ctx *ctx, const GLvoid *data);
uint8_t *mgl_pack_target(struct mgl_ctx *ctx, GLvoid *pixels, size_t size);
int mgl_detour(struct mgl_ctx *ctx, GLenum mode, GLint first, GLsizei count, GLenum type, const void *src, GLsizei instances);
void mgl_variants_changed(struct mgl_ctx *ctx);
void mgl_accum_clear(struct mgl_ctx *ctx);
void mgl_accum_release(struct mgl_ctx *ctx);
void mgl_draw_quad(struct mgl_ctx *ctx, id<MTLFunction> fragment, const void *constants, size_t size, id<MTLTexture> texture);
void mgl_fill_offscreen(struct mgl_ctx *ctx, int w, int h, const void *rgba, const float *depths);
int mgl_draw_values(struct mgl_ctx *ctx, const float *depths, const float *stencils, int w, int h, const float raster[2], const float zoom[2]);
struct mgl_store_modes;
int mgl_transfer_upload(struct mgl_ctx *ctx, GLenum target, GLsizei *w, GLsizei *h, GLsizei d, GLenum *format, GLenum *type, const GLvoid **pixels,
                        struct mgl_store_modes *kept);
int mgl_transfer_copy(struct mgl_ctx *ctx, GLenum target, GLint level, GLenum internal, int whole, GLint xoff, GLint yoff, GLint zoff, GLint x, GLint y,
                      GLsizei w, GLsizei h);
int mgl_transfer_read(struct mgl_ctx *ctx, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels);
void mgl_swap_rows(struct mgl_ctx *ctx, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels);
id<MTLCommandBuffer> mgl_between_passes(struct mgl_ctx *ctx);
int mgl_sample_count_for(struct mgl_ctx *ctx, GLsizei asked);
void mgl_front_follows(struct mgl_ctx *ctx);
id<MTLTexture> mgl_last_shown(struct mgl_ctx *ctx);
void mgl_end_blit(struct mgl_ctx *ctx);
void mgl_drop_other_buffers(struct mgl_ctx *ctx);
int mgl_draw_sample_buffers(struct mgl_ctx *ctx);
void mgl_polygon_stipple(struct mgl_ctx *ctx, const void *words);
void mgl_fragment_draw(struct mgl_ctx *ctx, int kind);
int mgl_clip_form(struct mgl_ctx *ctx, struct mgl_program *p);
const char *mgl_vertex_text(struct mgl_ctx *ctx, struct mgl_program *p);
id<MTLFunction> mgl_clipped_function(struct mgl_ctx *ctx, struct mgl_program *p);
void mgl_clip_release(struct mgl_program *p);
void mgl_clip_bind(struct mgl_ctx *ctx, struct mgl_program *p, int form);
void mgl_capture_free(struct mgl_capture *c);
int mgl_capture_find(const struct mgl_capture *c, const char *name, int element);
int mgl_vertex_program(struct mgl_ctx *ctx, struct mgl_program **out);
float *mgl_capture_vertices(struct mgl_ctx *ctx, struct mgl_program *p, GLint first, GLsizei count, GLsizei instances);
unsigned mgl_next_program_serial(void);
unsigned mgl_program_serials_gone(void);
int mgl_program_serial_gone(unsigned serial);
void mgl_program_index(struct mgl_program *p);
int mgl_program_uniform(const struct mgl_program *p, const char *name);
uint64_t mgl_matrix_serial(const struct mgl_ctx *ctx);
int mgl_legacy_source(int which, int index);
int mgl_program_link_sources(struct mgl_ctx *ctx, struct mgl_program *p, const char *vs, const char *fs);
char *mgl_ffp_stage_source(struct mgl_ctx *ctx, int stage, const char *other);
/* The varyings a program's own stage shares with a fixed-function one; the bits from MGL_VARYING_COORDS are texture coordinates. */
enum { MGL_VARYING_COLOR = 1, MGL_VARYING_SECONDARY = 2, MGL_VARYING_FOG = 4, MGL_VARYING_COORDS = 8 };
unsigned mgl_ffp_varyings(const char *source);
struct mgl_program *mgl_ffp_partner(struct mgl_ctx *ctx, int stage, unsigned varyings);
struct mgl_program *mgl_ffp_program(struct mgl_ctx *ctx);
id<MTLFunction> mgl_program_fragment(struct mgl_ctx *ctx, struct mgl_program *p, int alpha_test, int no_depth, unsigned broadcast,
                                     int coverage, unsigned variant, struct mgl_program *vp);
int mgl_program_broadcasts(struct mgl_program *p);
int mgl_alpha_test_on(struct mgl_ctx *ctx);
void mgl_arb_release(struct mgl_ctx *ctx);
void mgl_arb_enable_changed(struct mgl_ctx *ctx);
void mgl_arb_capture_limits(void);
GLint mgl_arb_error_position(struct mgl_ctx *ctx);
const char *mgl_arb_error_string(struct mgl_ctx *ctx);

void mgl_legacy_link(struct mgl_program *p);
void mgl_legacy_fill(struct mgl_ctx *ctx, struct mgl_program *p);

int mgl_debug_bytes(MTLPixelFormat f);
void mgl_debug_decode(MTLPixelFormat f, const uint8_t *p, float out[4]);
void mgl_debug_pass(struct mgl_ctx *ctx, const char *what, id<MTLTexture> const *colors, int ncolors, id<MTLTexture> depth, int draws);
void mgl_debug_frame_end(struct mgl_ctx *ctx);
extern int mgl_pink_lists;
void mgl_pink_read(struct mgl_ctx *ctx, struct mgl_texture *t);
void mgl_pink_frame(struct mgl_ctx *ctx);
void mgl_debug_draw(struct mgl_ctx *ctx, struct mgl_program *vp, struct mgl_program *fp);
void mgl_debug_targets(struct mgl_ctx *ctx, const char *names);
void mgl_arb_debug(struct mgl_ctx *ctx, unsigned names[2], const char *dir);
struct mgl_texture *mgl_texture_lookup(struct mgl_ctx *ctx, GLuint name);
struct mgl_program *mgl_arb_stage_program(struct mgl_ctx *ctx, int stage);

void mgl_watch_memory(struct mgl_share *share, int leaves);
void mgl_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
enum { MGL_WORK_AGAIN = -1, MGL_WORK_SHADER, MGL_WORK_PROGRAM, MGL_WORK_RELINK, MGL_WORK_METAL, MGL_WORK_PIPELINE, MGL_WORK_KINDS };
int mgl_work_begin(const char *format, ...) __attribute__((format(printf, 1, 2)));
void mgl_work_end(int work, int kind);
void mgl_work_describe(char *out, size_t size);
/* Counts draws by what they do with depths and by shape. */
enum { MGL_SHAPE_TRIANGLES, MGL_SHAPE_STRIPS, MGL_SHAPE_FANS, MGL_SHAPE_QUADS, MGL_SHAPE_JOINED, MGL_SHAPES };
enum { MGL_DEPTHS_WRITTEN = 1, MGL_DEPTHS_FLAT = 2, MGL_DEPTHS_CLIPPED = 4, MGL_DEPTHS_FUNC = 8, MGL_DEPTHS_STAGE = 64, MGL_DEPTHS = 256 };
extern unsigned mgl_depth_uses[MGL_DEPTHS + 1][MGL_SHAPES + 1];
extern int mgl_turns_triangles;
void mgl_left_out(void); /* a draw without a program that Metal takes */
void mgl_refused(const char *log, const char *text, const char *format, ...) __attribute__((format(printf, 3, 4)));
void mgl_lost(const char *name); /* notes the first call that has no context */
void mgl_dump_failed(const char *text, const char *kind, const char *error);
void mgl_dump_source(const char *kind, GLuint name, const char *extension, const char *text, size_t size);

#endif
