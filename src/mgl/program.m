#include "fixed.h"

#include <stdlib.h>
#include <string.h>

#include "../log.h"

#define CTX                                                                                                            \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return
#define CTXV(v)                                                                                                        \
    struct mgl_ctx *ctx = mgl_current;                                                                                 \
    if (!ctx) return v

char *s32_gl_invariant_position(const char *text);

static uint32_t new_object_name(struct mgl_share *s)
{
    for (;;) {
        uint32_t name = ++s->next_object;
        if (!mgl_names_get(&s->programs, name) && !mgl_names_get(&s->shaders, name)) return name;
    }
}

static struct mgl_shader *shader_named(struct mgl_ctx *ctx, GLuint name)
{
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_shader *s = mgl_names_get(&ctx->share->shaders, name);
    pthread_mutex_unlock(&ctx->share->lock);
    return s;
}

static struct mgl_program *program_named(struct mgl_ctx *ctx, GLuint name)
{
    pthread_mutex_lock(&ctx->share->lock);
    struct mgl_program *p = mgl_names_get(&ctx->share->programs, name);
    pthread_mutex_unlock(&ctx->share->lock);
    return p;
}

struct mgl_program *mgl_program_named(struct mgl_ctx *ctx, GLuint name) { return program_named(ctx, name); }

GLuint mgl_glCreateShader(GLenum type)
{
    CTXV(0);
    if (type != GL_VERTEX_SHADER && type != GL_FRAGMENT_SHADER && type != GL_GEOMETRY_SHADER &&
        type != GL_TESS_CONTROL_SHADER && type != GL_TESS_EVALUATION_SHADER) {
        mgl_error(ctx, GL_INVALID_ENUM);
        return 0;
    }
    struct mgl_shader *s = calloc(1, sizeof(*s));
    s->type = type;
    pthread_mutex_lock(&ctx->share->lock);
    s->name = new_object_name(ctx->share);
    mgl_names_put(&ctx->share->shaders, s->name, s);
    pthread_mutex_unlock(&ctx->share->lock);
    return s->name;
}

void mgl_shader_source(GLuint name, GLsizei count, const char *const *strings, const GLint *lengths)
{
    CTX;
    struct mgl_shader *s = shader_named(ctx, name);
    if (!s) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    size_t total = 1;
    for (GLsizei k = 0; k < count; ++k)
        total += strings[k] ? (lengths && lengths[k] >= 0 ? (size_t)lengths[k] : strlen(strings[k])) : 0;
    char *text = malloc(total), *at = text;
    for (GLsizei k = 0; k < count; ++k) {
        if (!strings[k]) continue;
        size_t n = lengths && lengths[k] >= 0 ? (size_t)lengths[k] : strlen(strings[k]);
        memcpy(at, strings[k], n);
        at += n;
    }
    *at = 0;
    free(s->source);
    s->source = text;
    s->counted = 0;
}

void mgl_glCompileShader(GLuint name)
{
    CTX;
    struct mgl_shader *s = shader_named(ctx, name);
    if (!s) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    free(s->log);
    s->log = NULL;
    if (s->source) mgl_dump_source(s->type == GL_VERTEX_SHADER ? "vs" : s->type == GL_FRAGMENT_SHADER ? "fs" : "other", name, "glsl", s->source, strlen(s->source));
    if (s->type == GL_GEOMETRY_SHADER || s->type == GL_TESS_CONTROL_SHADER || s->type == GL_TESS_EVALUATION_SHADER) {
        s->compiled = 1;
        s->log = strdup("");
        return;
    }
    const char *source = s->source ? s->source : "", *kind = s->type == GL_VERTEX_SHADER ? "vertex" : "fragment";
    int work = mgl_work_begin("the check of %s shader %u, %zu bytes", kind, name, strlen(source));
    s->compiled = mgl_sl_compile_check(s->type == GL_VERTEX_SHADER ? MGL_VERTEX : MGL_FRAGMENT, source, &s->log);
    mgl_work_end(work, s->counted ? MGL_WORK_AGAIN : MGL_WORK_SHADER);
    s->counted = 1;
    if (s->compiled) return;
    mgl_refused(s->log, source, "%s shader %u of %zu bytes did not compile", kind, name, strlen(source));
    mgl_dump_failed(s->source, "glsl", s->log);
}

void mgl_shader_release(struct mgl_ctx *ctx, struct mgl_shader *s)
{
    (void)ctx;
    free(s->source);
    free(s->log);
    free(s);
}

void mgl_glDeleteShader(GLuint name)
{
    CTX;
    struct mgl_shader *s = shader_named(ctx, name);
    if (!s) return;
    s->deleted = 1;
    if (s->attached) return;
    pthread_mutex_lock(&ctx->share->lock);
    mgl_names_remove(&ctx->share->shaders, name);
    pthread_mutex_unlock(&ctx->share->lock);
    mgl_shader_release(ctx, s);
}

GLboolean mgl_glIsShader(GLuint name)
{
    CTXV(GL_FALSE);
    return (GLboolean)(shader_named(ctx, name) != NULL);
}

void mgl_glGetShaderiv(GLuint name, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_shader *s = shader_named(ctx, name);
    if (!s) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    switch (pname) {
    case GL_SHADER_TYPE: *out = (GLint)s->type; break;
    case GL_DELETE_STATUS: *out = s->deleted; break;
    case GL_COMPILE_STATUS: *out = s->compiled; break;
    case GL_INFO_LOG_LENGTH: *out = s->log && *s->log ? (GLint)strlen(s->log) + 1 : 0; break;
    case GL_SHADER_SOURCE_LENGTH: *out = s->source ? (GLint)strlen(s->source) + 1 : 0; break;
    default: mgl_error(ctx, GL_INVALID_ENUM); break;
    }
}

static void copy_out(const char *text, GLsizei size, GLsizei *length, GLchar *out)
{
    if (!text) text = "";
    GLsizei n = (GLsizei)strlen(text);
    if (size <= 0) {
        if (length) *length = 0;
        return;
    }
    if (n > size - 1) n = size - 1;
    if (out) {
        memcpy(out, text, (size_t)n);
        out[n] = 0;
    }
    if (length) *length = n;
}

void mgl_glGetShaderInfoLog(GLuint name, GLsizei size, GLsizei *length, GLchar *out)
{
    CTX;
    struct mgl_shader *s = shader_named(ctx, name);
    if (!s) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    copy_out(s->log, size, length, out);
}

void mgl_glGetShaderSource(GLuint name, GLsizei size, GLsizei *length, GLchar *out)
{
    CTX;
    struct mgl_shader *s = shader_named(ctx, name);
    if (!s) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    copy_out(s->source, size, length, out);
}

static const char *const exported[] = {
    "ModelViewMatrix", "ProjectionMatrix", "ModelViewProjectionMatrix", "TextureMatrix", "NormalMatrix",
    "TextureEnvColor", "ClipPlane", "Vertex", "Normal", "Color", "SecondaryColor", "FogCoord", "MultiTexCoord",
};

static int exported_name(const char *name)
{
    if (strncmp(name, "mgl_", 4)) return 0;
    for (size_t k = 0; k < sizeof(exported) / sizeof(exported[0]); ++k) {
        size_t n = strlen(exported[k]);
        if (strncmp(name + 4, exported[k], n)) continue;
        const char *rest = name + 4 + n;
        if (!*rest || !strcmp(rest, "Inverse") || !strcmp(rest, "Transpose") || !strcmp(rest, "InverseTranspose") ||
            (!strcmp(exported[k], "MultiTexCoord") && rest[0] >= '0' && rest[0] <= '7' && !rest[1]))
            return 1;
    }
    return 0;
}

static const char *visible_name(const char *name, char *buffer, size_t size)
{
    if (strncmp(name, "mgl_", 4)) return name;
    snprintf(buffer, size, "gl_%s", name + 4);
    return buffer;
}

static int uniform_rank(const char *name)
{
    if (strncmp(name, "mgl_", 4)) return 0;
    return exported_name(name) ? 1 : 2;
}

static void order_uniforms(struct mgl_program *p)
{
    int n = p->sl.nuniforms, at = 0;
    struct mgl_sl_uniform *sorted = calloc((size_t)n + 1, sizeof(*sorted));
    for (int rank = 0; rank < 3; ++rank) {
        for (int k = 0; k < n; ++k)
            if (uniform_rank(p->sl.uniforms[k].name) == rank) sorted[at++] = p->sl.uniforms[k];
        if (rank == 0) p->nlocated = at;
        if (rank == 1) p->nvisible = at;
    }
    memcpy(p->sl.uniforms, sorted, sizeof(*sorted) * (size_t)n);
    free(sorted);
}

static unsigned hash_name(const char *name, size_t length)
{
    unsigned h = 2166136261u;
    for (size_t k = 0; k < length; ++k) h = (h ^ (uint8_t)name[k]) * 16777619u;
    return h ^ h >> 15;
}

static void forget_index(struct mgl_program *p)
{
    free(p->sampled);
    free(p->first_location);
    free(p->names);
    p->sampled = p->first_location = p->names = NULL;
    p->nsampled = 0;
    p->names_size = 0;
}

/* What draws and lookups would otherwise search all uniforms for. */
void mgl_program_index(struct mgl_program *p)
{
    int n = p->sl.nuniforms, location = 0;
    forget_index(p);
    p->sampled = malloc(((size_t)n + 1) * sizeof(int));
    p->first_location = malloc(((size_t)n + 1) * sizeof(int));
    p->names_size = 4;
    while (p->names_size < 2 * (unsigned)n) p->names_size *= 2;
    p->names = calloc(p->names_size, sizeof(int));
    for (int k = 0; k < n; ++k) {
        const struct mgl_sl_uniform *u = &p->sl.uniforms[k];
        if (u->sampled) p->sampled[p->nsampled++] = k;
        p->first_location[k] = location;
        location += u->array;
        unsigned at = hash_name(u->name, strlen(u->name)) & (p->names_size - 1);
        while (p->names[at]) at = (at + 1) & (p->names_size - 1);
        p->names[at] = k + 1;
    }
}

static int uniform_named(const struct mgl_program *p, const char *name, size_t length)
{
    if (!p->names) return -1;
    for (unsigned at = hash_name(name, length) & (p->names_size - 1); p->names[at]; at = (at + 1) & (p->names_size - 1)) {
        const char *own = p->sl.uniforms[p->names[at] - 1].name;
        if (!strncmp(own, name, length) && !own[length]) return p->names[at] - 1;
    }
    return -1;
}

int mgl_program_uniform(const struct mgl_program *p, const char *name) { return uniform_named(p, name, strlen(name)); }

/* The blocks of bindable uniforms come last. */
static int visible_blocks(const struct mgl_program *p)
{
    int n = p->sl.nblocks;
    while (n && p->sl.blocks[n - 1].bindable) --n;
    return n;
}

static int attribute_visible(const struct mgl_sl_attribute *a)
{
    return strncmp(a->name, "mgl_", 4) || exported_name(a->name);
}

static struct mgl_sl_attribute *visible_attribute(struct mgl_program *p, GLuint index)
{
    for (int k = 0; k < p->sl.nattributes; ++k)
        if (attribute_visible(&p->sl.attributes[k]) && index-- == 0) return &p->sl.attributes[k];
    return NULL;
}

static int visible_attributes(struct mgl_program *p)
{
    int n = 0;
    for (int k = 0; k < p->sl.nattributes; ++k) n += attribute_visible(&p->sl.attributes[k]);
    return n;
}

GLuint mgl_glCreateProgram(void)
{
    CTXV(0);
    struct mgl_program *p = calloc(1, sizeof(*p));
    pthread_mutex_lock(&ctx->share->lock);
    p->name = new_object_name(ctx->share);
    snprintf(p->title, sizeof(p->title), "program %u", p->name);
    mgl_names_put(&ctx->share->programs, p->name, p);
    pthread_mutex_unlock(&ctx->share->lock);
    return p->name;
}

void mgl_glAttachShader(GLuint program, GLuint shader)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    struct mgl_shader *s = shader_named(ctx, shader);
    if (!p || !s) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (int k = 0; k < p->nshaders; ++k)
        if (p->shaders[k] == s) {
            mgl_error(ctx, GL_INVALID_OPERATION);
            return;
        }
    if (p->nshaders == (int)(sizeof(p->shaders) / sizeof(p->shaders[0]))) return;
    p->shaders[p->nshaders++] = s;
    ++s->attached;
}

static void detach(struct mgl_ctx *ctx, struct mgl_program *p, int k)
{
    struct mgl_shader *s = p->shaders[k];
    memmove(&p->shaders[k], &p->shaders[k + 1], sizeof(p->shaders[0]) * (size_t)(p->nshaders - k - 1));
    --p->nshaders;
    if (--s->attached == 0 && s->deleted) {
        pthread_mutex_lock(&ctx->share->lock);
        mgl_names_remove(&ctx->share->shaders, s->name);
        pthread_mutex_unlock(&ctx->share->lock);
        mgl_shader_release(ctx, s);
    }
}

void mgl_glDetachShader(GLuint program, GLuint shader)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    for (int k = 0; k < p->nshaders; ++k)
        if (p->shaders[k]->name == shader) {
            detach(ctx, p, k);
            return;
        }
    mgl_error(ctx, GL_INVALID_OPERATION);
}

void mgl_glGetAttachedShaders(GLuint program, GLsizei max, GLsizei *count, GLuint *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    GLsizei n = 0;
    for (int k = 0; p && k < p->nshaders && n < max; ++k) out[n++] = p->shaders[k]->name;
    if (count) *count = n;
}

static void bind_name(struct mgl_sl_binding **list, int *count, const char *name, int location)
{
    for (int k = 0; k < *count; ++k)
        if (!strcmp((*list)[k].name, name)) {
            (*list)[k].location = location;
            return;
        }
    *list = realloc(*list, sizeof(**list) * (size_t)(*count + 1));
    (*list)[*count].name = strdup(name);
    (*list)[*count].location = location;
    ++*count;
}

void mgl_glBindAttribLocation(GLuint program, GLuint index, const GLchar *name)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p || !name) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    bind_name(&p->attrib_binds, &p->nattrib_binds, name, (int)index);
}

void mgl_glBindFragDataLocation(GLuint program, GLuint color, const GLchar *name)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p || !name) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    bind_name(&p->frag_binds, &p->nfrag_binds, name, (int)color);
}

void mgl_glBindFragDataLocationEXT(GLuint program, GLuint color, const GLchar *name)
{
    mgl_glBindFragDataLocation(program, color, name);
}

static void serial_gone(unsigned serial);

static void clear_link(struct mgl_program *p)
{
    if (p->serial) serial_gone(p->serial);
    mgl_transform_unlink(p);
    forget_index(p);
    p->building = 0;
    for (int s = 0; s < MGL_STAGES; ++s) {
        if (p->builds[s]) mgl_build_drop(p->builds[s]);
        p->builds[s] = NULL;
        [p->functions[s] release];
        p->functions[s] = nil;
        free(p->defaults[s]);
        p->defaults[s] = NULL;
    }
    [p->fragment_library release];
    p->fragment_library = nil;
    [p->alpha_function release];
    p->alpha_function = nil;
    [p->no_depth_library release];
    p->no_depth_library = nil;
    for (int k = 0; k < p->nbroadcast; ++k) [p->broadcast[k].function release];
    p->nbroadcast = 0;
    for (int k = 0; k < 2; ++k) {
        [p->no_depth_functions[k] release];
        p->no_depth_functions[k] = nil;
    }
    mgl_capture_free(p->capture);
    [p->points release];
    p->points = nil;
    mgl_lines_free(p->lines);
    mgl_clip_release(p);
    p->lines = NULL;
    p->writes_point_size = 0;
    p->capture = NULL;
    mgl_sl_free(&p->sl);
    free(p->sampler_units);
    p->sampler_units = NULL;
    free(p->locations);
    p->locations = NULL;
    p->nlocations = 0;
    free(p->builtins);
    free(p->copies);
    p->builtins = NULL;
    p->copies = NULL;
    p->nbuiltins = 0;
    free(p->bindables);
    p->bindables = NULL;
    p->linked = 0;
}

static id<MTLFunction> specialized(id<MTLLibrary> library, int alpha_test, char **log)
{
    MTLFunctionConstantValues *values = [MTLFunctionConstantValues new];
    bool on = alpha_test != 0;
    [values setConstantValue:&on type:MTLDataTypeBool atIndex:0];
    NSError *error = nil;
    id<MTLFunction> f = [library newFunctionWithName:@"main0" constantValues:values error:&error];
    [values release];
    if (!f && log) {
        const char *text = error.localizedDescription.UTF8String;
        *log = strdup(text ? text : "Metal specialization failed");
    }
    return f;
}

void mgl_dump_source(const char *kind, GLuint name, const char *extension, const char *text, size_t size)
{
    static const char *dir;
    static int checked;
    static unsigned serial;
    if (!checked) {
        dir = getenv("S32_GL_SHADER_DUMP");
        checked = 1;
    }
    if (!dir) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/%05u-%s-%u.%s", dir, __atomic_add_fetch(&serial, 1, __ATOMIC_RELAXED), kind, name, extension);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fwrite(text, 1, size, f);
    fclose(f);
}

void mgl_dump_failed(const char *text, const char *kind, const char *error)
{
    static const char *dir;
    static int checked, count;
    if (!checked) {
        checked = 1;
        dir = getenv("S32_MGL_FAIL_DUMP");
    }
    if (!dir || count >= 50) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/failed-%03d.%s", dir, count++, kind);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "// %s\n%s", error ? error : "", text ? text : "");
    fclose(f);
}

int mgl_program_broadcasts(struct mgl_program *p)
{
    return p->sl.noutputs == 1 && p->sl.outputs[0].location == 0 && !strcmp(p->sl.outputs[0].name, "mgl_FragColor");
}

/* the text of a program's fragment function for a pipeline that needs more than its own; NULL if that will do */
char *mgl_program_fragment_text(struct mgl_program *p, int no_depth, unsigned broadcast, int coverage, unsigned variant, struct mgl_program *vp)
{
    if (!mgl_program_broadcasts(p)) broadcast = 0;
    const char *base = no_depth && p->sl.msl_no_depth ? p->sl.msl_no_depth : p->sl.msl[MGL_FRAGMENT];
    if (!base) return NULL;
    if (!broadcast && !coverage && !variant) return base == p->sl.msl[MGL_FRAGMENT] ? NULL : strdup(base);
    int back[2] = {0, 0};
    if (variant & MGL_FRAGMENT_TWO_SIDE) mgl_back_colors(vp->sl.msl[MGL_VERTEX], back);
    char *msl = broadcast ? mgl_sl_broadcast(base, broadcast) : strdup(base);
    if (msl && (coverage || variant)) {
        char *covered = mgl_fragment_text(msl, coverage, variant, back);
        free(msl);
        msl = covered;
    }
    return msl;
}

static id<MTLFunction> broadcast_function(struct mgl_ctx *ctx, struct mgl_program *p, int alpha_test, int no_depth, unsigned mask,
                                          int coverage, unsigned variant, struct mgl_program *vp)
{
    const char *base = no_depth && p->sl.msl_no_depth ? p->sl.msl_no_depth : p->sl.msl[MGL_FRAGMENT];
    uint64_t key = mask | (base == p->sl.msl_no_depth ? 1u << 8 : 0) | (alpha_test ? 1u << 9 : 0) | (unsigned)coverage << 10 | (uint64_t)variant << 15;
    int back[2] = {0, 0};
    if (variant & MGL_FRAGMENT_TWO_SIDE) mgl_back_colors(vp->sl.msl[MGL_VERTEX], back);
    for (int k = 0; k < p->nbroadcast; ++k)
        if (p->broadcast[k].key == key && !memcmp(p->broadcast[k].back, back, sizeof(back))) return p->broadcast[k].function;
    id<MTLFunction> f = nil;
    char *msl = mgl_program_fragment_text(p, no_depth, mask, coverage, variant, vp);
    if (msl) {
        @autoreleasepool {
            char *log = NULL, name[96];
            snprintf(name, sizeof(name), "another form of the fragment shader of %s", p->title);
            id<MTLLibrary> library = mgl_library(ctx->device, msl, name, &log);
            if (log) mgl_refused(log, msl, "Metal refuses %s", name);
            free(log);
            if (library) f = p->sl.alpha_test ? specialized(library, alpha_test, NULL) : [library newFunctionWithName:@"main0"];
            [library release];
        }
        free(msl);
    }
    if (f && p->nbroadcast < 16) {
        p->broadcast[p->nbroadcast].key = key;
        memcpy(p->broadcast[p->nbroadcast].back, back, sizeof(back));
        p->broadcast[p->nbroadcast++].function = f;
    } else if (f) {
        [f autorelease];
    }
    return f;
}

id<MTLFunction> mgl_program_fragment(struct mgl_ctx *ctx, struct mgl_program *p, int alpha_test, int no_depth, unsigned broadcast,
                                     int coverage, unsigned variant, struct mgl_program *vp)
{
    alpha_test = alpha_test && p->sl.alpha_test;
    if (!mgl_program_broadcasts(p)) broadcast = 0;
    if (broadcast || coverage || variant) {
        id<MTLFunction> f = broadcast_function(ctx, p, alpha_test, no_depth, broadcast, coverage, variant, vp);
        if (f) return f;
    }
    if (no_depth && p->sl.msl_no_depth) {
        id<MTLFunction> *f = &p->no_depth_functions[alpha_test];
        if (!*f) {
            @autoreleasepool {
                char *log = NULL, name[96];
                snprintf(name, sizeof(name), "the fragment shader without depth of %s", p->title);
                if (!p->no_depth_library) p->no_depth_library = mgl_library(ctx->device, p->sl.msl_no_depth, name, &log);
                if (log) mgl_refused(log, p->sl.msl_no_depth, "Metal refuses %s", name);
                free(log);
                if (p->no_depth_library)
                    *f = p->sl.alpha_test ? specialized(p->no_depth_library, alpha_test, NULL)
                                          : [p->no_depth_library newFunctionWithName:@"main0"];
            }
        }
        if (*f) return *f;
    }
    if (!alpha_test || !p->fragment_library) return p->functions[MGL_FRAGMENT];
    if (!p->alpha_function) {
        @autoreleasepool {
            p->alpha_function = specialized(p->fragment_library, 1, NULL);
        }
    }
    return p->alpha_function ? p->alpha_function : p->functions[MGL_FRAGMENT];
}

id<MTLFunction> mgl_compile_msl(struct mgl_ctx *ctx, const char *msl)
{
    id<MTLLibrary> library = mgl_library(ctx->device, msl, "a helper shader", NULL);
    id<MTLFunction> f = [library newFunctionWithName:@"main0"];
    [library release];
    return f;
}

/* waits for the functions of a program that was linked a short while ago */
static pthread_mutex_t finishing = PTHREAD_MUTEX_INITIALIZER;

void mgl_program_finish(struct mgl_program *p)
{
    pthread_mutex_lock(&finishing);
    char *log = NULL;
    for (int s = 0; p->building && s < MGL_STAGES; ++s) {
        if (!p->builds[s]) continue;
        id<MTLLibrary> library = mgl_build_finish(p->builds[s], &log);
        p->builds[s] = NULL;
        if (s == MGL_FRAGMENT && p->sl.alpha_test && library) {
            p->functions[s] = specialized(library, 0, &log);
            if (!p->functions[s]) mgl_refused(log, NULL, "Metal refuses to specialize the fragment shader of %s", p->title);
            p->fragment_library = [library retain];
        } else {
            p->functions[s] = [library newFunctionWithName:@"main0"];
        }
        [library release];
        if (!p->functions[s]) p->linked = 0;
    }
    p->building = 0;
    if (!p->linked && log) {
        free(p->log);
        p->log = log;
        log = NULL;
    }
    free(log);
    pthread_mutex_unlock(&finishing);
}

/* what makes a stage, or if that is done, the function and the library it comes from; the caller lets go of all three */
struct mgl_build *mgl_program_stage(struct mgl_program *p, int stage, id<MTLFunction> *function, id<MTLLibrary> *library)
{
    pthread_mutex_lock(&finishing);
    struct mgl_build *b = p->builds[stage] ? mgl_build_share(p->builds[stage]) : NULL;
    *function = b ? nil : [p->functions[stage] retain];
    if (library) *library = b ? nil : [p->fragment_library retain];
    pthread_mutex_unlock(&finishing);
    return b;
}

/* Each link has another number, and what is kept for a link is found by it. gone has a bit for each number that no program has any more. */
static pthread_mutex_t gone_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t *gone;
static unsigned gone_words, gone_count;

unsigned mgl_next_program_serial(void)
{
    static unsigned serials;
    return __atomic_add_fetch(&serials, 1, __ATOMIC_RELAXED);
}

static void serial_gone(unsigned serial)
{
    unsigned word = serial / 32;
    pthread_mutex_lock(&gone_lock);
    if (word >= gone_words) {
        unsigned words = word < 32 ? 64 : word * 2;
        gone = realloc(gone, words * sizeof(*gone));
        memset(gone + gone_words, 0, (words - gone_words) * sizeof(*gone));
        gone_words = words;
    }
    if (!(gone[word] & 1u << serial % 32)) {
        gone[word] |= 1u << serial % 32;
        __atomic_add_fetch(&gone_count, 1, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&gone_lock);
}

unsigned mgl_program_serials_gone(void) { return __atomic_load_n(&gone_count, __ATOMIC_RELAXED); }

int mgl_program_serial_gone(unsigned serial)
{
    pthread_mutex_lock(&gone_lock);
    int is = serial / 32 < gone_words && (gone[serial / 32] >> serial % 32 & 1);
    pthread_mutex_unlock(&gone_lock);
    return is;
}

int mgl_program_link_sources(struct mgl_ctx *ctx, struct mgl_program *p, const char *vs, const char *fs)
{
    clear_link(p);
    free(p->log);
    p->log = NULL;
    char *made[MGL_STAGES] = {NULL, NULL};
    if (!ctx->core && !p->separable && !vs && fs) vs = made[MGL_VERTEX] = mgl_ffp_stage_source(ctx, MGL_VERTEX, fs);
    if (!ctx->core && !p->separable && !fs && vs) fs = made[MGL_FRAGMENT] = mgl_ffp_stage_source(ctx, MGL_FRAGMENT, vs);
    for (int s = 0; s < MGL_STAGES; ++s) p->made[s] = made[s] != NULL;
    p->varyings = made[MGL_VERTEX] ? mgl_ffp_varyings(fs) : made[MGL_FRAGMENT] ? mgl_ffp_varyings(vs) : 0;
    const char *sources[MGL_STAGES] = {vs, fs};
    char *changed = NULL;
    if (!sources[MGL_VERTEX] && !(p->separable && sources[MGL_FRAGMENT])) {
        p->log = strdup("a vertex shader is required\n");
        goto done;
    }
    if (sources[MGL_VERTEX]) changed = s32_gl_invariant_position(sources[MGL_VERTEX]);
    if (changed) sources[MGL_VERTEX] = changed;
    @autoreleasepool {
        if (!mgl_sl_link(sources, p->attrib_binds, p->nattrib_binds, p->frag_binds, p->nfrag_binds, &p->sl)) {
            p->log = p->sl.log ? strdup(p->sl.log) : strdup("link failed\n");
            mgl_sl_free(&p->sl);
            goto done;
        }
        for (int s = 0; s < MGL_STAGES; ++s)
            if (p->sl.msl[s]) p->builds[s] = mgl_build_begin(ctx->device, p->sl.msl[s], s, p->title), p->building = 1;
    }
    for (int s = 0; s < MGL_STAGES; ++s) {
        if (p->sl.default_size[s] > 0) {
            p->defaults[s] = calloc(1, (size_t)p->sl.default_size[s]);
            p->defaults_dirty[s] = 1;
        }
    }
    p->sampler_units = calloc((size_t)(p->sl.nsamplers + 1), sizeof(GLint));
    order_uniforms(p);
    mgl_program_index(p);
    int n = 0;
    for (int k = 0; k < p->nlocated; ++k) n += p->sl.uniforms[k].array;
    p->locations = calloc((size_t)(n + 1), sizeof(*p->locations));
    for (int k = 0; k < p->nlocated; ++k)
        for (int e = 0; e < p->sl.uniforms[k].array; ++e) {
            p->locations[p->nlocations].uniform = k;
            p->locations[p->nlocations].element = e;
            ++p->nlocations;
        }
    memset(p->block_bindings, 0, sizeof(p->block_bindings));
    if (visible_blocks(p) < p->sl.nblocks) p->bindables = calloc((size_t)p->sl.nblocks, sizeof(*p->bindables));
    for (int k = visible_blocks(p); k < p->sl.nblocks && k < 64; ++k) p->block_bindings[k] = UINT32_MAX;
    for (int k = 0; p->sl.msl[MGL_FRAGMENT] && k < p->sl.nuniforms; ++k)
        if (p->sl.uniforms[k].shadow && p->sl.uniforms[k].used[MGL_FRAGMENT]) p->shadows = strstr(p->sl.msl[MGL_FRAGMENT], "mgl_DepthColor(") ? 2 : 1;
    mgl_legacy_link(p);
    p->counts = (p->sl.msl[MGL_VERTEX] && strstr(p->sl.msl[MGL_VERTEX], "[[vertex_id]]")) || (p->sl.msl[MGL_FRAGMENT] && strstr(p->sl.msl[MGL_FRAGMENT], "[[primitive_id]]"));
    char *refused = mgl_transform_link(ctx, p, sources[MGL_VERTEX] ? sources[MGL_VERTEX] : "");
    if (refused) {
        struct mgl_transform_link *kept = p->transform;
        p->transform = NULL;
        clear_link(p);
        p->transform = kept;
        p->log = refused;
        goto done;
    }
    p->linked = 1;
    p->serial = mgl_next_program_serial();
    p->log = strdup(p->sl.log ? p->sl.log : "");
    if (ctx->program == p) ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES;
done:
    free(changed);
    free(made[MGL_VERTEX]);
    free(made[MGL_FRAGMENT]);
    return p->linked;
}

void mgl_glLinkProgram(GLuint program)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (ctx->transform.mode && p == ctx->program) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    const char *sources[MGL_STAGES] = {NULL, NULL}, *parts[MGL_STAGES][p->nshaders + 1];
    char *joined[MGL_STAGES] = {NULL, NULL};
    int nparts[MGL_STAGES] = {0, 0};
    for (int k = 0; k < p->nshaders; ++k) {
        struct mgl_shader *s = p->shaders[k];
        int stage = s->type == GL_FRAGMENT_SHADER ? MGL_FRAGMENT : MGL_VERTEX;
        if (s->type == GL_VERTEX_SHADER || s->type == GL_FRAGMENT_SHADER) {
            if ((sources[stage] = s->source)) parts[stage][nparts[stage]++] = s->source;
        } else {
            static int warned;
            if (!warned++) mgl_log("program %u has a stage other than vertex and fragment; not supported yet", program);
            clear_link(p);
            free(p->log);
            p->log = strdup("only vertex and fragment shaders are supported\n");
            return;
        }
    }
    for (int s = 0; s < MGL_STAGES; ++s)
        if (nparts[s] == 1) sources[s] = parts[s][0];
        else if (nparts[s]) sources[s] = joined[s] = mgl_sl_join(s, parts[s], nparts[s]);
    size_t bytes = (sources[MGL_VERTEX] ? strlen(sources[MGL_VERTEX]) : 0) + (sources[MGL_FRAGMENT] ? strlen(sources[MGL_FRAGMENT]) : 0);
    int work = mgl_work_begin("the translation of program %u, %zu bytes", program, bytes);
    int linked = mgl_program_link_sources(ctx, p, sources[MGL_VERTEX], sources[MGL_FRAGMENT]);
    mgl_work_end(work, p->counted ? MGL_WORK_RELINK : MGL_WORK_PROGRAM);
    p->counted = 1;
    if (!linked) mgl_refused(p->log, NULL, "program %u of %zu bytes did not link", program, bytes);
    for (int s = 0; s < MGL_STAGES; ++s) free(joined[s]);
}

void mgl_program_release(struct mgl_ctx *ctx, struct mgl_program *p)
{
    while (p->nshaders) detach(ctx, p, p->nshaders - 1);
    clear_link(p);
    mgl_transform_release(p);
    for (int k = 0; k < p->nattrib_binds; ++k) free((char *)p->attrib_binds[k].name);
    for (int k = 0; k < p->nfrag_binds; ++k) free((char *)p->frag_binds[k].name);
    free(p->attrib_binds);
    free(p->frag_binds);
    free(p->log);
    free(p);
}

void mgl_glUseProgram(GLuint program)
{
    MGL_LISTS(mgl_glUseProgram(program));
    CTX;
    struct mgl_program *p = program ? program_named(ctx, program) : NULL;
    if (program && !p) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (p == ctx->program) return;
    if (ctx->transform.mode) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    struct mgl_program *old = ctx->program;
    ctx->program = p;
    if (p) ++p->in_use;
    if (old && --old->in_use == 0 && old->deleted) {
        pthread_mutex_lock(&ctx->share->lock);
        mgl_names_remove(&ctx->share->programs, old->name);
        pthread_mutex_unlock(&ctx->share->lock);
        mgl_program_release(ctx, old);
    }
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

void mgl_glDeleteProgram(GLuint program)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p) return;
    p->deleted = 1;
    if (p->in_use) return;
    pthread_mutex_lock(&ctx->share->lock);
    mgl_names_remove(&ctx->share->programs, program);
    pthread_mutex_unlock(&ctx->share->lock);
    mgl_program_release(ctx, p);
}

GLboolean mgl_glIsProgram(GLuint name)
{
    CTXV(GL_FALSE);
    return (GLboolean)(program_named(ctx, name) != NULL);
}

void mgl_glValidateProgram(GLuint program) { (void)program; }

static int max_name(struct mgl_program *p, int which)
{
    int m = 0;
    if (which == 0)
        for (int k = 0; k < p->nvisible; ++k) {
            int n = (int)strlen(p->sl.uniforms[k].name) + (p->sl.uniforms[k].array > 1 ? 3 : 0) + 1 -
                    (k >= p->nlocated ? 1 : 0);
            if (n > m) m = n;
        }
    if (which == 1)
        for (int k = 0; k < p->sl.nattributes; ++k) {
            if (!attribute_visible(&p->sl.attributes[k])) continue;
            int n = (int)strlen(p->sl.attributes[k].name) + 1 - (strncmp(p->sl.attributes[k].name, "mgl_", 4) ? 0 : 1);
            if (n > m) m = n;
        }
    if (which == 2)
        for (int k = 0; k < visible_blocks(p); ++k) {
            int n = (int)strlen(p->sl.blocks[k].name) + 1;
            if (n > m) m = n;
        }
    return m;
}

void mgl_glGetProgramiv(GLuint program, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    switch (pname) {
    case GL_LINK_STATUS: *out = p->linked; break;
    case GL_DELETE_STATUS: *out = p->deleted; break;
    case GL_VALIDATE_STATUS: *out = p->linked; break;
    case GL_INFO_LOG_LENGTH: *out = p->log && *p->log ? (GLint)strlen(p->log) + 1 : 0; break;
    case GL_ATTACHED_SHADERS: *out = p->nshaders; break;
    case GL_PROGRAM_SEPARABLE: *out = p->separable; break;
    case GL_ACTIVE_UNIFORMS: *out = p->nvisible; break;
    case GL_ACTIVE_UNIFORM_MAX_LENGTH: *out = max_name(p, 0); break;
    case GL_ACTIVE_ATTRIBUTES: *out = visible_attributes(p); break;
    case GL_ACTIVE_ATTRIBUTE_MAX_LENGTH: *out = max_name(p, 1); break;
    case GL_ACTIVE_UNIFORM_BLOCKS: *out = visible_blocks(p); break;
    case GL_ACTIVE_UNIFORM_BLOCK_MAX_NAME_LENGTH: *out = max_name(p, 2); break;
    case GL_PROGRAM_BINARY_RETRIEVABLE_HINT: *out = 0; break;
    default:
        if (!mgl_transform_program_get(p, pname, out)) mgl_error(ctx, GL_INVALID_ENUM);
        break;
    }
}

void mgl_glGetProgramInfoLog(GLuint program, GLsizei size, GLsizei *length, GLchar *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    copy_out(p->log, size, length, out);
}

static int parse_index(const char *name, size_t *base_len)
{
    size_t n = strlen(name);
    *base_len = n;
    if (n < 3 || name[n - 1] != ']') return 0;
    const char *open = strrchr(name, '[');
    if (!open) return 0;
    *base_len = (size_t)(open - name);
    return atoi(open + 1);
}

/* A bindable structure has the location of its first member. */
static GLint structure_location(struct mgl_program *p, const char *name)
{
    size_t length = strlen(name);
    if (length > 3 && !strcmp(name + length - 3, "[0]")) length -= 3;
    for (int k = 0; k < p->nlocations; ++k) {
        int block = p->sl.uniforms[p->locations[k].uniform].bindable;
        if (!block) continue;
        const char *own = p->sl.blocks[block - 1].name + strlen("mgl_Bindable_");
        if (strlen(own) == length && !strncmp(own, name, length)) return k;
    }
    return -1;
}

GLint mgl_glGetUniformLocation(GLuint program, const GLchar *name)
{
    CTXV(-1);
    struct mgl_program *p = program_named(ctx, program);
    if (!p || !p->linked || !name) {
        if (!p || !p->linked) mgl_error(ctx, GL_INVALID_OPERATION);
        return -1;
    }
    size_t base_len;
    int element = parse_index(name, &base_len);
    size_t length = strlen(name);
    int k = uniform_named(p, name, length);
    if (k >= 0 && k < p->nlocated) return p->first_location[k];
    if (base_len != length) k = uniform_named(p, name, base_len);
    if (base_len != length && k >= 0 && k < p->nlocated && element < p->sl.uniforms[k].array) return p->first_location[k] + element;
    return p->bindables ? structure_location(p, name) : -1;
}

GLint mgl_glGetAttribLocation(GLuint program, const GLchar *name)
{
    CTXV(-1);
    struct mgl_program *p = program_named(ctx, program);
    if (!p || !p->linked) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return -1;
    }
    for (int k = 0; k < p->sl.nattributes; ++k) {
        const char *a = p->sl.attributes[k].name;
        if (!attribute_visible(&p->sl.attributes[k])) continue;
        if (!strcmp(a, name) || (!strncmp(a, "mgl_", 4) && !strncmp(name, "gl_", 3) && !strcmp(a + 4, name + 3)))
            return p->sl.attributes[k].location;
    }
    return -1;
}

GLint mgl_glGetFragDataLocation(GLuint program, const GLchar *name)
{
    CTXV(-1);
    struct mgl_program *p = program_named(ctx, program);
    if (!p || !p->linked) return -1;
    for (int k = 0; k < p->sl.noutputs; ++k) {
        const struct mgl_sl_attribute *o = &p->sl.outputs[k];
        const size_t n = strlen(o->name);
        int element = 0, end = 0;
        if (strncmp(o->name, name, n)) continue;
        if (!name[n]) return o->location;
        if (o->array && o->location >= 0 && sscanf(name + n, "[%d]%n", &element, &end) == 1 && end && !name[n + (size_t)end])
            return element >= 0 && element < o->array ? o->location + element : -1;
    }
    return -1;
}

static int no_program(struct mgl_ctx *ctx, struct mgl_program *p)
{
    if (p) return 0;
    mgl_error(ctx, ctx->ffp ? GL_INVALID_OPERATION : GL_INVALID_VALUE);
    return 1;
}

GLuint mgl_glGetUniformBlockIndex(GLuint program, const GLchar *name)
{
    CTXV(GL_INVALID_INDEX);
    struct mgl_program *p = program_named(ctx, program);
    if (no_program(ctx, p)) return ctx->ffp ? 0 : GL_INVALID_INDEX;
    if (!p->linked) return GL_INVALID_INDEX;
    for (int k = 0; k < visible_blocks(p); ++k)
        if (!strcmp(p->sl.blocks[k].name, name)) return (GLuint)k;
    return GL_INVALID_INDEX;
}

void mgl_glUniformBlockBinding(GLuint program, GLuint index, GLuint binding)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (no_program(ctx, p)) return;
    if (index >= (GLuint)visible_blocks(p) || index >= 64) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    p->block_bindings[index] = binding;
    ctx->dirty |= MGL_DIRTY_UNIFORMS;
}

void mgl_glGetActiveUniformBlockiv(GLuint program, GLuint index, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (no_program(ctx, p)) return;
    if (index >= (GLuint)visible_blocks(p)) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_sl_block *b = &p->sl.blocks[index];
    switch (pname) {
    case GL_UNIFORM_BLOCK_BINDING: *out = (GLint)p->block_bindings[index]; break;
    case GL_UNIFORM_BLOCK_DATA_SIZE: *out = b->size; break;
    case GL_UNIFORM_BLOCK_NAME_LENGTH: *out = (GLint)strlen(b->name) + 1; break;
    case GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS: *out = 0; break;
    case GL_UNIFORM_BLOCK_REFERENCED_BY_VERTEX_SHADER: *out = b->used[MGL_VERTEX]; break;
    case GL_UNIFORM_BLOCK_REFERENCED_BY_FRAGMENT_SHADER: *out = b->used[MGL_FRAGMENT]; break;
    default: *out = 0; break;
    }
}

void mgl_glGetActiveUniformBlockName(GLuint program, GLuint index, GLsizei size, GLsizei *length, GLchar *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (no_program(ctx, p)) return;
    if (index >= (GLuint)visible_blocks(p)) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    copy_out(p->sl.blocks[index].name, size, length, out);
}

void mgl_uniform_indices(GLuint program, GLsizei n, const GLchar *const *names, GLuint *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (no_program(ctx, p)) return;
    for (GLsizei k = 0; k < n; ++k) {
        out[k] = names && names[k] ? (GLuint)mgl_program_uniform(p, names[k]) : GL_INVALID_INDEX;
    }
}

static const char *uniform_name(const struct mgl_sl_uniform *u, char *buffer, size_t size)
{
    char gl[256];
    snprintf(buffer, size, u->array > 1 ? "%s[0]" : "%s", visible_name(u->name, gl, sizeof(gl)));
    return buffer;
}

void mgl_glGetActiveUniformName(GLuint program, GLuint index, GLsizei size, GLsizei *length, GLchar *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (no_program(ctx, p)) return;
    if (index >= (GLuint)p->nvisible) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    char name[512];
    copy_out(uniform_name(&p->sl.uniforms[index], name, sizeof(name)), size, length, out);
}

void mgl_glGetActiveUniform(GLuint program, GLuint index, GLsizei size, GLsizei *length, GLint *count, GLenum *type,
                            GLchar *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p || index >= (GLuint)p->nvisible) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    struct mgl_sl_uniform *u = &p->sl.uniforms[index];
    char name[512];
    copy_out(uniform_name(u, name, sizeof(name)), size, length, out);
    if (count) *count = u->array;
    if (type) *type = u->type;
}

void mgl_glGetActiveAttrib(GLuint program, GLuint index, GLsizei size, GLsizei *length, GLint *count, GLenum *type,
                           GLchar *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    struct mgl_sl_attribute *a = p ? visible_attribute(p, index) : NULL;
    if (!a) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    char gl[256];
    copy_out(visible_name(a->name, gl, sizeof(gl)), size, length, out);
    if (count) *count = a->array;
    if (type) *type = a->type;
}

void mgl_glGetActiveUniformsiv(GLuint program, GLsizei n, const GLuint *indices, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (no_program(ctx, p)) return;
    for (GLsizei k = 0; k < n; ++k) {
        if (indices[k] >= (GLuint)p->nvisible) {
            out[k] = 0;
            continue;
        }
        struct mgl_sl_uniform *u = &p->sl.uniforms[indices[k]];
        switch (pname) {
        case GL_UNIFORM_TYPE: out[k] = (GLint)u->type; break;
        case GL_UNIFORM_SIZE: out[k] = u->array; break;
        case GL_UNIFORM_NAME_LENGTH: out[k] = (GLint)strlen(u->name) + 1; break;
        case GL_UNIFORM_BLOCK_INDEX: out[k] = -1; break;
        case GL_UNIFORM_OFFSET: out[k] = -1; break;
        case GL_UNIFORM_ARRAY_STRIDE: out[k] = -1; break;
        case GL_UNIFORM_MATRIX_STRIDE: out[k] = -1; break;
        default: out[k] = 0; break;
        }
    }
}

static int columns_of(GLenum type, int *rows)
{
    switch (type) {
    case GL_FLOAT_MAT2: *rows = 2; return 2;
    case GL_FLOAT_MAT3: *rows = 3; return 3;
    case GL_FLOAT_MAT4: *rows = 4; return 4;
    case GL_FLOAT_MAT2x3: *rows = 3; return 2;
    case GL_FLOAT_MAT2x4: *rows = 4; return 2;
    case GL_FLOAT_MAT3x2: *rows = 2; return 3;
    case GL_FLOAT_MAT3x4: *rows = 4; return 3;
    case GL_FLOAT_MAT4x2: *rows = 2; return 4;
    case GL_FLOAT_MAT4x3: *rows = 3; return 4;
    default: *rows = 0; return 0;
    }
}

static int components_of(GLenum type)
{
    switch (type) {
    case GL_FLOAT: case GL_INT: case GL_UNSIGNED_INT: case GL_BOOL: return 1;
    case GL_FLOAT_VEC2: case GL_INT_VEC2: case GL_UNSIGNED_INT_VEC2: case GL_BOOL_VEC2: return 2;
    case GL_FLOAT_VEC3: case GL_INT_VEC3: case GL_UNSIGNED_INT_VEC3: case GL_BOOL_VEC3: return 3;
    case GL_FLOAT_VEC4: case GL_INT_VEC4: case GL_UNSIGNED_INT_VEC4: case GL_BOOL_VEC4: return 4;
    default: return 0;
    }
}

static int element_stride(const struct mgl_sl_uniform *u)
{
    if (u->stride) return u->stride;
    int rows, cols = columns_of(u->type, &rows);
    if (cols) return cols * (u->matrix_stride ? u->matrix_stride : 16);
    return 16;
}

struct mgl_program *mgl_uniform_program(struct mgl_ctx *ctx)
{
    if (ctx->program) return ctx->program;
    return ctx->pipeline_obj ? ctx->pipeline_obj->active : NULL;
}

static struct mgl_program *current_program(struct mgl_ctx *ctx)
{
    struct mgl_program *p = mgl_uniform_program(ctx);
    if (!p || !p->linked) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return NULL;
    }
    return p;
}

/* bindable uniforms */

void mgl_glBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const GLvoid *data);

static struct mgl_buffer *bindable_buffer(struct mgl_ctx *ctx, struct mgl_program *p, int block)
{
    struct mgl_buffer *b = mgl_buffer_named(ctx, p->bindables[block]);
    return b && b->data && b->size >= p->sl.blocks[block].size ? b : NULL;
}

int mgl_bindables_ready(struct mgl_ctx *ctx, struct mgl_program *p)
{
    for (int k = visible_blocks(p); k < p->sl.nblocks; ++k) {
        int ok = bindable_buffer(ctx, p, k) != NULL;
        for (int j = visible_blocks(p); j < k; ++j) ok &= p->bindables[j] != p->bindables[k];
        if (ok) continue;
        mgl_error(ctx, GL_INVALID_OPERATION);
        return 0;
    }
    return 1;
}

/* A copy of the elements from the buffer; put_bindable writes it back. */
static uint8_t *get_bindable(struct mgl_ctx *ctx, struct mgl_program *p, struct mgl_uniform_loc loc, GLsizei count, GLintptr *at, GLsizeiptr *size)
{
    const struct mgl_sl_uniform *u = &p->sl.uniforms[loc.uniform];
    struct mgl_buffer *b = bindable_buffer(ctx, p, u->bindable - 1);
    if (!b) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return NULL;
    }
    int stride = element_stride(u);
    if (count > u->array - loc.element) count = u->array - loc.element;
    if (count < 0) count = 0;
    *at = (u->offset[MGL_VERTEX] >= 0 ? u->offset[MGL_VERTEX] : u->offset[MGL_FRAGMENT]) + loc.element * stride;
    *size = MIN((GLsizeiptr)count * stride, b->size - *at);
    if (b->gpu_write_serial) mgl_wait_serial(ctx, b->gpu_write_serial);
    uint8_t *copy = calloc(1, (size_t)count * (size_t)stride + 64);
    if (*size > 0) memcpy(copy, b->data + *at, (size_t)*size);
    return copy;
}

static void put_bindable(struct mgl_ctx *ctx, struct mgl_program *p, struct mgl_uniform_loc loc, uint8_t *copy, GLintptr at, GLsizeiptr size)
{
    struct mgl_buffer *kept = ctx->copy_write;
    ctx->copy_write = mgl_buffer_named(ctx, p->bindables[p->sl.uniforms[loc.uniform].bindable - 1]);
    if (size > 0) mgl_glBufferSubData(GL_COPY_WRITE_BUFFER, at, size, copy);
    ctx->copy_write = kept;
    free(copy);
}

static struct mgl_uniform_loc *bindable_location(struct mgl_ctx *ctx, GLuint program, GLint location, struct mgl_program **out)
{
    struct mgl_program *p = *out = program_named(ctx, program);
    if (!p) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return NULL;
    }
    if (p->linked && location >= 0 && location < p->nlocations && p->sl.uniforms[p->locations[location].uniform].bindable)
        return &p->locations[location];
    mgl_error(ctx, GL_INVALID_OPERATION);
    return NULL;
}

void mgl_glUniformBufferEXT(GLuint program, GLint location, GLuint buffer)
{
    CTX;
    struct mgl_program *p;
    if (location == -1 && program_named(ctx, program)) return;
    struct mgl_uniform_loc *loc = bindable_location(ctx, program, location, &p);
    if (!loc) return;
    struct mgl_buffer *b = mgl_buffer_named(ctx, buffer);
    if (buffer && !b) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (b) b->bindable = 1;
    p->bindables[p->sl.uniforms[loc->uniform].bindable - 1] = buffer;
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS;
}

GLint mgl_glGetUniformBufferSizeEXT(GLuint program, GLint location)
{
    CTXV(0);
    struct mgl_program *p;
    struct mgl_uniform_loc *loc = bindable_location(ctx, program, location, &p);
    return loc ? p->sl.blocks[p->sl.uniforms[loc->uniform].bindable - 1].size : 0;
}

GLintptr mgl_glGetUniformOffsetEXT(GLuint program, GLint location)
{
    CTXV(0);
    struct mgl_program *p;
    struct mgl_uniform_loc *loc = bindable_location(ctx, program, location, &p);
    if (!loc) return 0;
    const struct mgl_sl_uniform *u = &p->sl.uniforms[loc->uniform];
    return (u->offset[MGL_VERTEX] >= 0 ? u->offset[MGL_VERTEX] : u->offset[MGL_FRAGMENT]) + loc->element * element_stride(u);
}

static void write_vectors(uint8_t *dst, const struct mgl_sl_uniform *u, GLsizei count, int stride, int comps, int kind, const void *values)
{
    int is_bool = u->type == GL_BOOL || u->type == GL_BOOL_VEC2 || u->type == GL_BOOL_VEC3 || u->type == GL_BOOL_VEC4;
    for (GLsizei k = 0; k < count; ++k, dst += stride) {
        for (int c = 0; c < comps; ++c) {
            const uint8_t *src = (const uint8_t *)values + ((size_t)k * (size_t)comps + (size_t)c) * 4;
            if (is_bool) {
                uint32_t v;
                if (kind == 0) {
                    float f;
                    memcpy(&f, src, 4);
                    v = f != 0;
                } else {
                    memcpy(&v, src, 4);
                    v = v != 0;
                }
                memcpy(dst + c * 4, &v, 4);
            } else {
                memcpy(dst + c * 4, src, 4);
            }
        }
    }
}

static int accepts(const struct mgl_sl_uniform *u, int kind)
{
    switch (u->type) {
    case GL_BOOL: case GL_BOOL_VEC2: case GL_BOOL_VEC3: case GL_BOOL_VEC4: return 1;
    case GL_INT: case GL_INT_VEC2: case GL_INT_VEC3: case GL_INT_VEC4: return kind == 1;
    case GL_UNSIGNED_INT: case GL_UNSIGNED_INT_VEC2: case GL_UNSIGNED_INT_VEC3: case GL_UNSIGNED_INT_VEC4: return kind == 2;
    default: return kind == 0;
    }
}

/* kind: 0 float, 1 int, 2 uint */
static void set_uniform(struct mgl_program *p, GLint location, GLsizei count, int comps, int kind, const void *values)
{
    struct mgl_ctx *ctx = mgl_current;
    if (location < 0 || !p) return;
    if (location >= p->nlocations) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    struct mgl_uniform_loc loc = p->locations[location];
    struct mgl_sl_uniform *u = &p->sl.uniforms[loc.uniform];
    if (count < 0) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (u->sampled ? kind != 1 || comps != 1 : comps != components_of(u->type) || !accepts(u, kind) || (count > 1 && u->array < 2)) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (u->sampled) {
        for (GLsizei k = 0; k < count && loc.element + k < u->array; ++k)
            p->sampler_units[u->slot + loc.element + k] = ((const GLint *)values)[k];
        ctx->dirty |= MGL_DIRTY_TEXTURES;
        return;
    }
    int stride = element_stride(u);
    if (u->bindable) {
        GLintptr at;
        GLsizeiptr size;
        uint8_t *copy = get_bindable(ctx, p, loc, count, &at, &size);
        if (!copy) return;
        write_vectors(copy, u, MIN(count, u->array - loc.element), stride, comps, kind, values);
        put_bindable(ctx, p, loc, copy, at, size);
        return;
    }
    for (int s = 0; s < MGL_STAGES; ++s) {
        if (u->offset[s] < 0 || !p->defaults[s]) continue;
        write_vectors(p->defaults[s] + u->offset[s] + loc.element * stride, u, MIN(count, u->array - loc.element), stride, comps, kind, values);
        p->defaults_dirty[s] = 1;
    }
    ctx->dirty |= MGL_DIRTY_UNIFORMS;
}

static void write_matrices(uint8_t *dst, GLsizei count, int stride, int mstride, int cols, int rows, GLboolean transpose, const GLfloat *values)
{
    for (GLsizei k = 0; k < count; ++k, dst += stride) {
        const GLfloat *m = values + (size_t)k * (size_t)(cols * rows);
        for (int c = 0; c < cols; ++c)
            for (int r = 0; r < rows; ++r) {
                float v = transpose ? m[r * cols + c] : m[c * rows + r];
                memcpy(dst + c * mstride + r * 4, &v, 4);
            }
    }
}

static void set_matrix(struct mgl_program *p, GLint location, GLsizei count, int cols, int rows, GLboolean transpose,
                       const GLfloat *values)
{
    struct mgl_ctx *ctx = mgl_current;
    if (location < 0 || !p) return;
    if (location >= p->nlocations) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    struct mgl_uniform_loc loc = p->locations[location];
    struct mgl_sl_uniform *u = &p->sl.uniforms[loc.uniform];
    int urows, ucols = columns_of(u->type, &urows);
    if (ucols != cols || urows != rows || (count > 1 && u->array < 2)) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    int mstride = u->matrix_stride ? u->matrix_stride : 16;
    int stride = element_stride(u);
    if (u->bindable) {
        GLintptr at;
        GLsizeiptr size;
        uint8_t *copy = get_bindable(ctx, p, loc, count, &at, &size);
        if (!copy) return;
        write_matrices(copy, MIN(count, u->array - loc.element), stride, mstride, cols, rows, transpose, values);
        put_bindable(ctx, p, loc, copy, at, size);
        return;
    }
    for (int s = 0; s < MGL_STAGES; ++s) {
        if (u->offset[s] < 0 || !p->defaults[s]) continue;
        write_matrices(p->defaults[s] + u->offset[s] + loc.element * stride, MIN(count, u->array - loc.element), stride, mstride, cols, rows, transpose, values);
        p->defaults_dirty[s] = 1;
    }
    ctx->dirty |= MGL_DIRTY_UNIFORMS;
}

#define UNIFORM_V(suffix, ctype, comps, kind)                                                                          \
    void mgl_glUniform##suffix##v(GLint location, GLsizei count, const ctype *v)                                       \
    {                                                                                                                  \
        CTX;                                                                                                           \
        MGL_LISTS_COPY(v, sizeof(*v) * comps * (size_t)MAX(count, 0), mgl_glUniform##suffix##v(location, count, kept)); \
        set_uniform(current_program(ctx), location, count, comps, kind, v);                                            \
    }                                                                                                                  \
    void mgl_glProgramUniform##suffix##v(GLuint program, GLint location, GLsizei count, const ctype *v)                \
    {                                                                                                                  \
        CTX;                                                                                                           \
        set_uniform(program_named(ctx, program), location, count, comps, kind, v);                                     \
    }

UNIFORM_V(1f, GLfloat, 1, 0)
UNIFORM_V(2f, GLfloat, 2, 0)
UNIFORM_V(3f, GLfloat, 3, 0)
UNIFORM_V(4f, GLfloat, 4, 0)
UNIFORM_V(1i, GLint, 1, 1)
UNIFORM_V(2i, GLint, 2, 1)
UNIFORM_V(3i, GLint, 3, 1)
UNIFORM_V(4i, GLint, 4, 1)
UNIFORM_V(1ui, GLuint, 1, 2)
UNIFORM_V(2ui, GLuint, 2, 2)
UNIFORM_V(3ui, GLuint, 3, 2)
UNIFORM_V(4ui, GLuint, 4, 2)

void mgl_glUniform1f(GLint l, GLfloat x) { mgl_glUniform1fv(l, 1, &x); }
void mgl_glUniform2f(GLint l, GLfloat x, GLfloat y) { GLfloat v[2] = {x, y}; mgl_glUniform2fv(l, 1, v); }
void mgl_glUniform3f(GLint l, GLfloat x, GLfloat y, GLfloat z) { GLfloat v[3] = {x, y, z}; mgl_glUniform3fv(l, 1, v); }
void mgl_glUniform4f(GLint l, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { GLfloat v[4] = {x, y, z, w}; mgl_glUniform4fv(l, 1, v); }
void mgl_glUniform1i(GLint l, GLint x) { mgl_glUniform1iv(l, 1, &x); }
void mgl_glUniform2i(GLint l, GLint x, GLint y) { GLint v[2] = {x, y}; mgl_glUniform2iv(l, 1, v); }
void mgl_glUniform3i(GLint l, GLint x, GLint y, GLint z) { GLint v[3] = {x, y, z}; mgl_glUniform3iv(l, 1, v); }
void mgl_glUniform4i(GLint l, GLint x, GLint y, GLint z, GLint w) { GLint v[4] = {x, y, z, w}; mgl_glUniform4iv(l, 1, v); }
void mgl_glUniform1ui(GLint l, GLuint x) { mgl_glUniform1uiv(l, 1, &x); }
void mgl_glUniform2ui(GLint l, GLuint x, GLuint y) { GLuint v[2] = {x, y}; mgl_glUniform2uiv(l, 1, v); }
void mgl_glUniform3ui(GLint l, GLuint x, GLuint y, GLuint z) { GLuint v[3] = {x, y, z}; mgl_glUniform3uiv(l, 1, v); }
void mgl_glUniform4ui(GLint l, GLuint x, GLuint y, GLuint z, GLuint w) { GLuint v[4] = {x, y, z, w}; mgl_glUniform4uiv(l, 1, v); }

#define UNIFORM_M(suffix, cols, rows)                                                                                  \
    void mgl_glUniformMatrix##suffix##fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat *v)         \
    {                                                                                                                  \
        CTX;                                                                                                           \
        MGL_LISTS_COPY(v, sizeof(*v) * cols * rows * (size_t)MAX(count, 0),                                            \
                       mgl_glUniformMatrix##suffix##fv(location, count, transpose, kept));                             \
        set_matrix(current_program(ctx), location, count, cols, rows, transpose, v);                                   \
    }

UNIFORM_M(2, 2, 2)
UNIFORM_M(3, 3, 3)
UNIFORM_M(4, 4, 4)
UNIFORM_M(2x3, 2, 3)
UNIFORM_M(2x4, 2, 4)
UNIFORM_M(3x2, 3, 2)
UNIFORM_M(3x4, 3, 4)
UNIFORM_M(4x2, 4, 2)
UNIFORM_M(4x3, 4, 3)

static void get_uniform(GLuint program, GLint location, int as_float, void *out)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p || !p->linked || location < 0 || location >= p->nlocations) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    struct mgl_uniform_loc loc = p->locations[location];
    struct mgl_sl_uniform *u = &p->sl.uniforms[loc.uniform];
    if (u->sampled) {
        GLint v = p->sampler_units[u->slot + loc.element];
        if (as_float) *(GLfloat *)out = (GLfloat)v;
        else *(GLint *)out = v;
        return;
    }
    int s = u->offset[MGL_VERTEX] >= 0 ? MGL_VERTEX : MGL_FRAGMENT;
    const uint8_t *src;
    uint8_t held[128];
    if (u->bindable) {
        GLintptr at;
        GLsizeiptr size;
        uint8_t *copy = get_bindable(ctx, p, loc, 1, &at, &size);
        if (!copy) return;
        memcpy(held, copy, sizeof(held) < (size_t)element_stride(u) ? sizeof(held) : (size_t)element_stride(u));
        free(copy);
        src = held;
    } else {
        if (u->offset[s] < 0 || !p->defaults[s]) return;
        src = p->defaults[s] + u->offset[s] + loc.element * element_stride(u);
    }
    int rows, cols = columns_of(u->type, &rows);
    int is_float = cols || u->type == GL_FLOAT || u->type == GL_FLOAT_VEC2 || u->type == GL_FLOAT_VEC3 || u->type == GL_FLOAT_VEC4;
    if (cols) {
        int mstride = u->matrix_stride ? u->matrix_stride : 16;
        for (int c = 0; c < cols; ++c)
            for (int r = 0; r < rows; ++r) {
                float f;
                memcpy(&f, src + c * mstride + r * 4, 4);
                if (as_float) ((GLfloat *)out)[c * rows + r] = f;
                else ((GLint *)out)[c * rows + r] = (GLint)lrintf(f);
            }
        return;
    }
    int comps = components_of(u->type);
    for (int c = 0; c < comps; ++c) {
        uint32_t raw;
        memcpy(&raw, src + c * 4, 4);
        if (is_float) {
            float f;
            memcpy(&f, &raw, 4);
            if (as_float) ((GLfloat *)out)[c] = f;
            else ((GLint *)out)[c] = (GLint)lrintf(f);
        } else {
            if (as_float) ((GLfloat *)out)[c] = (GLfloat)(int32_t)raw;
            else ((GLint *)out)[c] = (GLint)raw;
        }
    }
}

void mgl_glGetUniformfv(GLuint program, GLint location, GLfloat *out) { get_uniform(program, location, 1, out); }
void mgl_glGetUniformiv(GLuint program, GLint location, GLint *out) { get_uniform(program, location, 0, out); }
void mgl_glGetUniformuiv(GLuint program, GLint location, GLuint *out) { get_uniform(program, location, 0, out); }

static void program_ref(struct mgl_program *p)
{
    if (p) ++p->in_use;
}

static void program_unref(struct mgl_ctx *ctx, struct mgl_program *p)
{
    if (!p || --p->in_use > 0 || !p->deleted) return;
    pthread_mutex_lock(&ctx->share->lock);
    mgl_names_remove(&ctx->share->programs, p->name);
    pthread_mutex_unlock(&ctx->share->lock);
    mgl_program_release(ctx, p);
}

void mgl_glProgramParameteri(GLuint program, GLenum pname, GLint value)
{
    CTX;
    struct mgl_program *p = program_named(ctx, program);
    if (!p) {
        mgl_error(ctx, GL_INVALID_VALUE);
        return;
    }
    if (pname == GL_PROGRAM_SEPARABLE) p->separable = value != 0;
}

void mgl_glGenProgramPipelines(GLsizei n, GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        names[k] = mgl_names_gen(&ctx->pipeline_objs);
        struct mgl_pipeline_obj *po = calloc(1, sizeof(*po));
        po->name = names[k];
        mgl_names_put(&ctx->pipeline_objs, names[k], po);
    }
}

static struct mgl_pipeline_obj *pipeline_named(struct mgl_ctx *ctx, GLuint name, int create)
{
    struct mgl_pipeline_obj *po = mgl_names_get(&ctx->pipeline_objs, name);
    if (!po && create && name) {
        po = calloc(1, sizeof(*po));
        po->name = name;
        mgl_names_put(&ctx->pipeline_objs, name, po);
    }
    return po;
}

void mgl_glDeleteProgramPipelines(GLsizei n, const GLuint *names)
{
    CTX;
    for (GLsizei k = 0; k < n; ++k) {
        struct mgl_pipeline_obj *po = mgl_names_remove(&ctx->pipeline_objs, names[k]);
        if (!po) continue;
        if (ctx->pipeline_obj == po) ctx->pipeline_obj = NULL;
        for (int s = 0; s < MGL_STAGES; ++s) program_unref(ctx, po->stages[s]);
        program_unref(ctx, po->control);
        program_unref(ctx, po->evaluation);
        free(po);
    }
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

void mgl_glBindProgramPipeline(GLuint name)
{
    CTX;
    ctx->pipeline_obj = name ? pipeline_named(ctx, name, 1) : NULL;
    ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

GLboolean mgl_glIsProgramPipeline(GLuint name)
{
    CTXV(GL_FALSE);
    return (GLboolean)(mgl_names_get(&ctx->pipeline_objs, name) != NULL);
}

static void set_stage(struct mgl_ctx *ctx, struct mgl_program **slot, struct mgl_program *p)
{
    if (*slot == p) return;
    program_ref(p);
    program_unref(ctx, *slot);
    *slot = p;
}

void mgl_glUseProgramStages(GLuint pipeline, GLbitfield stages, GLuint program)
{
    CTX;
    struct mgl_pipeline_obj *po = pipeline_named(ctx, pipeline, 1);
    struct mgl_program *p = program ? program_named(ctx, program) : NULL;
    if (!po || (program && !p)) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    if (stages == GL_ALL_SHADER_BITS) stages = GL_VERTEX_SHADER_BIT | GL_FRAGMENT_SHADER_BIT | GL_TESS_CONTROL_SHADER_BIT | GL_TESS_EVALUATION_SHADER_BIT;
    if (stages & GL_VERTEX_SHADER_BIT) set_stage(ctx, &po->stages[MGL_VERTEX], p);
    if (stages & GL_FRAGMENT_SHADER_BIT) set_stage(ctx, &po->stages[MGL_FRAGMENT], p);
    if (stages & GL_TESS_CONTROL_SHADER_BIT) set_stage(ctx, &po->control, p);
    if (stages & GL_TESS_EVALUATION_SHADER_BIT) set_stage(ctx, &po->evaluation, p);
    if (po == ctx->pipeline_obj) ctx->dirty |= MGL_DIRTY_PIPELINE | MGL_DIRTY_UNIFORMS | MGL_DIRTY_TEXTURES | MGL_DIRTY_VERTEX;
}

void mgl_glActiveShaderProgram(GLuint pipeline, GLuint program)
{
    CTX;
    struct mgl_pipeline_obj *po = pipeline_named(ctx, pipeline, 1);
    if (!po) return;
    po->active = program ? program_named(ctx, program) : NULL;
}

void mgl_glValidateProgramPipeline(GLuint pipeline) { (void)pipeline; }

void mgl_glGetProgramPipelineiv(GLuint pipeline, GLenum pname, GLint *out)
{
    CTX;
    struct mgl_pipeline_obj *po = pipeline_named(ctx, pipeline, 0);
    if (!po) {
        mgl_error(ctx, GL_INVALID_OPERATION);
        return;
    }
    switch (pname) {
    case GL_ACTIVE_PROGRAM: *out = po->active ? (GLint)po->active->name : 0; break;
    case GL_VERTEX_SHADER: *out = po->stages[MGL_VERTEX] ? (GLint)po->stages[MGL_VERTEX]->name : 0; break;
    case GL_FRAGMENT_SHADER: *out = po->stages[MGL_FRAGMENT] ? (GLint)po->stages[MGL_FRAGMENT]->name : 0; break;
    case GL_TESS_CONTROL_SHADER: *out = po->control ? (GLint)po->control->name : 0; break;
    case GL_TESS_EVALUATION_SHADER: *out = po->evaluation ? (GLint)po->evaluation->name : 0; break;
    case GL_VALIDATE_STATUS: *out = 1; break;
    case GL_INFO_LOG_LENGTH: *out = 0; break;
    default: *out = 0; break;
    }
}

void mgl_glGetProgramPipelineInfoLog(GLuint pipeline, GLsizei size, GLsizei *length, GLchar *out)
{
    (void)pipeline;
    copy_out("", size, length, out);
}

void mgl_glProgramUniform1f(GLuint p, GLint l, GLfloat x) { mgl_glProgramUniform1fv(p, l, 1, &x); }
void mgl_glProgramUniform2f(GLuint p, GLint l, GLfloat x, GLfloat y) { GLfloat v[2] = {x, y}; mgl_glProgramUniform2fv(p, l, 1, v); }
void mgl_glProgramUniform3f(GLuint p, GLint l, GLfloat x, GLfloat y, GLfloat z) { GLfloat v[3] = {x, y, z}; mgl_glProgramUniform3fv(p, l, 1, v); }
void mgl_glProgramUniform4f(GLuint p, GLint l, GLfloat x, GLfloat y, GLfloat z, GLfloat w) { GLfloat v[4] = {x, y, z, w}; mgl_glProgramUniform4fv(p, l, 1, v); }
void mgl_glProgramUniform1i(GLuint p, GLint l, GLint x) { mgl_glProgramUniform1iv(p, l, 1, &x); }
void mgl_glProgramUniform2i(GLuint p, GLint l, GLint x, GLint y) { GLint v[2] = {x, y}; mgl_glProgramUniform2iv(p, l, 1, v); }
void mgl_glProgramUniform3i(GLuint p, GLint l, GLint x, GLint y, GLint z) { GLint v[3] = {x, y, z}; mgl_glProgramUniform3iv(p, l, 1, v); }
void mgl_glProgramUniform4i(GLuint p, GLint l, GLint x, GLint y, GLint z, GLint w) { GLint v[4] = {x, y, z, w}; mgl_glProgramUniform4iv(p, l, 1, v); }
void mgl_glProgramUniform1ui(GLuint p, GLint l, GLuint x) { mgl_glProgramUniform1uiv(p, l, 1, &x); }
void mgl_glProgramUniform2ui(GLuint p, GLint l, GLuint x, GLuint y) { GLuint v[2] = {x, y}; mgl_glProgramUniform2uiv(p, l, 1, v); }
void mgl_glProgramUniform3ui(GLuint p, GLint l, GLuint x, GLuint y, GLuint z) { GLuint v[3] = {x, y, z}; mgl_glProgramUniform3uiv(p, l, 1, v); }
void mgl_glProgramUniform4ui(GLuint p, GLint l, GLuint x, GLuint y, GLuint z, GLuint w) { GLuint v[4] = {x, y, z, w}; mgl_glProgramUniform4uiv(p, l, 1, v); }

#define PROGRAM_UNIFORM_M(suffix, cols, rows)                                                                          \
    void mgl_glProgramUniformMatrix##suffix##fv(GLuint program, GLint location, GLsizei count, GLboolean transpose,   \
                                                const GLfloat *v)                                                    \
    {                                                                                                                  \
        CTX;                                                                                                           \
        set_matrix(program_named(ctx, program), location, count, cols, rows, transpose, v);                            \
    }

PROGRAM_UNIFORM_M(2, 2, 2)
PROGRAM_UNIFORM_M(3, 3, 3)
PROGRAM_UNIFORM_M(4, 4, 4)
PROGRAM_UNIFORM_M(2x3, 2, 3)
PROGRAM_UNIFORM_M(2x4, 2, 4)
PROGRAM_UNIFORM_M(3x2, 3, 2)
PROGRAM_UNIFORM_M(3x4, 3, 4)
PROGRAM_UNIFORM_M(4x2, 4, 2)
PROGRAM_UNIFORM_M(4x3, 4, 3)
