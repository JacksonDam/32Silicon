#ifndef S32_MGL_SHADER_H
#define S32_MGL_SHADER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MGL_VERTEX, MGL_FRAGMENT, MGL_STAGES };
enum { MGL_VERTEX_BUFFER_TOP = 30 };
enum { MGL_VERTEX_BINDABLE = 12, MGL_FRAGMENT_BINDABLE = 16, MGL_BINDABLE_SIZE = 65536 };

struct mgl_sl_uniform {
    char *name;
    unsigned type;
    int array;
    int stride;
    int matrix_stride;
    int offset[MGL_STAGES];
    int slot;
    int used[MGL_STAGES];
    unsigned target;
    int shadow;
    int sampled;
    int bindable;
};

struct mgl_sl_block {
    char *name;
    int size;
    int used[MGL_STAGES];
    int bindable;
};

struct mgl_sl_attribute {
    char *name;
    unsigned type;
    int array;
    int location;
    unsigned kind;
};

struct mgl_sl_program {
    char *log;
    char *msl[MGL_STAGES];
    char *msl_no_depth;
    int default_index[MGL_STAGES];
    int default_size[MGL_STAGES];
    int nuniforms;
    struct mgl_sl_uniform *uniforms;
    int nblocks;
    struct mgl_sl_block *blocks;
    int nattributes;
    struct mgl_sl_attribute *attributes;
    int noutputs;
    struct mgl_sl_attribute *outputs;
    int nsamplers;
    int alpha_test;
};

struct mgl_sl_binding {
    const char *name;
    int location;
};

enum { MGL_ARB_PARAMS = 1024 };

struct mgl_arb_info {
    int instructions, tex_instructions, temporaries, parameters, attributes, address_registers;
    int env_size, local_size, position_invariant, error_position;
    int texture_targets[16];
    unsigned shadow_units;
};

char *mgl_arb_translate(int stage, const char *source, size_t size, struct mgl_arb_info *info, char **error);

int mgl_sl_compile_check(int stage, const char *source, char **log);
int mgl_sl_link(const char *const sources[MGL_STAGES], const struct mgl_sl_binding *attributes, int nattributes,
                const struct mgl_sl_binding *outputs, int noutputs, struct mgl_sl_program *out);
char *mgl_sl_join(int stage, const char *const *sources, int count);
void mgl_sl_free(struct mgl_sl_program *program);
char *mgl_sl_broadcast(const char *msl, unsigned mask);

#ifdef __cplusplus
}
#endif

#endif
