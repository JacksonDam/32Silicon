#include "../record.h"
#include "bridge.h"
#include "longtail.h"
#include "handles.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"
#include "../fork_locks.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct entry {
    const char *name;
    const struct bridge_def *def;
    uint32_t address;
    int missing;
    int used;
    int core;
    struct entry *next;
};

struct stub {
    bridge_fn fn;
    int plain;          /* neither OpenGL nor traced: dispatch only calls fn */
    const char *name;
    struct entry *entry;
    int traced;
    int gl;
    int glname;
    bridge_fn alt;
    int glu;
    int alt_deferred, alt_invalidate;
};

#ifdef S32_MGL
int s32_mgl_enabled;
#define s32_mgl_glu(c, fn) s32_host->mgl_glu(c, fn)
#else
#define s32_mgl_glu(c, fn) (fn)(c)
#endif

uint64_t s32_gl_epoch;

enum { GL_QUIET, GL_CHANGES, GL_DRAWS };

/* What a graphics call can do to texture and renderbuffer contents: nothing (state, bindings, buffers, programs,
   queries, syncs), write the attachments of the bound draw framebuffer (draws and clears), or anything (the rest).
   Blits and the indexed enables decide for themselves in gl.c. */
static int gl_class(const char *name)
{
    static const char *const prefixes[] = {"_gl", "_CGL", "_agl", "_IOSurface", "_CVOpenGL", "_CVPixelBuffer",
                                           "_CVBuffer", "_CVImageBuffer"};
    static const char *const quiet_prefixes[] = {
        "_glGet", "_glIs", "_glUniform", "_glProgramUniform", "_glVertex", "_glBindBuffer", "_glBindVertexArray",
        "_glBindSampler", "_glBindTexture", "_glActiveTexture", "_glClientActiveTexture", "_glSamplerParameter",
        "_glBlend", "_glColorMask", "_glColorPointer", "_glColor3", "_glColor4", "_glDepthFunc", "_glDepthMask",
        "_glDepthRange", "_glDepthBounds", "_glViewport", "_glStencil", "_glCullFace", "_glFrontFace",
        "_glPolygonMode", "_glPolygonOffset", "_glLineWidth", "_glLineStipple", "_glPointSize", "_glPointParameter",
        "_glUseProgram", "_glBufferData", "_glBufferSubData", "_glBufferParameter", "_glMapBuffer", "_glUnmapBuffer",
        "_glFlush", "_glFinish", "_glBeginQuery", "_glEndQuery", "_glGenQueries", "_glDeleteQueries",
        "_glQueryCounter", "_glFenceSync", "_glClientWaitSync", "_glWaitSync", "_glDeleteSync", "_glGenBuffers",
        "_glDeleteBuffers", "_glGenVertexArrays", "_glDeleteVertexArrays", "_glGenSamplers", "_glDeleteSamplers",
        "_glGenTextures", "_glGenFramebuffers", "_glDeleteFramebuffers", "_glGenRenderbuffers", "_glBindRenderbuffer",
        "_glEnableVertexAttribArray", "_glDisableVertexAttribArray", "_glEnableClientState",
        "_glDisableClientState", "_glNormal", "_glTexCoord", "_glMultiTexCoord", "_glSecondaryColor", "_glFogCoord",
        "_glEdgeFlag", "_glIndexPointer", "_glElementPointerAPPLE", "_glPixelStore", "_glHint", "_glClearColor",
        "_glClearDepth", "_glClearStencil", "_glAlphaFunc", "_glShadeModel", "_glMatrixMode", "_glLoadIdentity",
        "_glLoadMatrix", "_glMultMatrix", "_glPushMatrix", "_glPopMatrix", "_glTranslate", "_glRotate", "_glScale",
        "_glOrtho", "_glFrustum", "_glTexEnv", "_glTexGen", "_glMaterial", "_glLight", "_glFog", "_glColorMaterial",
        "_glProgramEnvParameter", "_glProgramLocalParameter", "_glBindProgramARB", "_glGenProgramsARB",
        "_glDeleteProgramsARB", "_glProgramStringARB", "_glCreateShader", "_glShaderSource", "_glCompileShader",
        "_glCreateProgram", "_glAttachShader", "_glAttachObjectARB", "_glDetachShader", "_glLinkProgram",
        "_glDeleteShader", "_glDeleteProgram", "_glDeleteObjectARB", "_glValidateProgram", "_glBindAttribLocation",
        "_glBindFragDataLocation", "_glUniformBlockBinding", "_glProvokingVertex", "_glPrimitiveRestartIndex",
        "_glTransformFeedbackVaryings", "_glBeginTransformFeedback", "_glEndTransformFeedback",
        "_glPauseTransformFeedback", "_glResumeTransformFeedback", "_glBindTransformFeedback",
        "_glGenTransformFeedbacks", "_glDeleteTransformFeedbacks", "_glPatchParameter", "_glMinSampleShading",
        "_glSampleMask", "_glSampleCoverage", "_glLogicOp", "_glClipPlane", "_glClampColor", "_glBindFramebuffer",
        "_glFramebufferTexture", "_glFramebufferRenderbuffer", "_glReadBuffer", "_glDrawBuffer",
        "_glCheckFramebufferStatus", "_glBlitFramebuffer", "_glEnablei", "_glDisablei", "_glEnableIndexedEXT",
        "_glDisableIndexedEXT"};
    static const char *const quiet[] = {"_glEnable", "_glDisable", "_glEnd", "_glPushAttrib", "_CGLGetCurrentContext",
                                        "_CGLLockContext", "_CGLUnlockContext", "_CGLGetParameter",
                                        "_CGLGetShareGroup", "_CGLGetPixelFormat", "_CGLDescribePixelFormat",
                                        "_CGLGetVirtualScreen", "_CGLGetOption", "_CGLGetGlobalOption",
                                        "_CGLErrorString"};
    if (!strncmp(name, "_gli", 4)) return GL_QUIET;
    int gl = 0;
    for (size_t k = 0; k < sizeof(prefixes) / sizeof(prefixes[0]) && !gl; ++k)
        gl = !strncmp(name, prefixes[k], strlen(prefixes[k]));
    if (!gl) return GL_QUIET;
    for (size_t k = 0; k < sizeof(quiet) / sizeof(quiet[0]); ++k)
        if (!strcmp(name, quiet[k])) return GL_QUIET;
    for (size_t k = 0; k < sizeof(quiet_prefixes) / sizeof(quiet_prefixes[0]); ++k)
        if (!strncmp(name, quiet_prefixes[k], strlen(quiet_prefixes[k]))) return GL_QUIET;
    if (!strncmp(name, "_glDraw", 7) || !strncmp(name, "_glMultiDraw", 12)) return GL_DRAWS;
    if (!strcmp(name, "_glClear") || !strncmp(name, "_glClearBuffer", 14) || !strcmp(name, "_glBegin")) return GL_DRAWS;
    return GL_CHANGES;
}

#ifdef S32_MGL
static int draws_through_glu(const char *name)
{
    static const char *const prefixes[] = {"_gluOrtho", "_gluPerspective", "_gluPickMatrix", "_gluLookAt", "_gluBuild",
                                           "_gluScaleImage", "_gluSphere", "_gluCylinder", "_gluDisk", "_gluPartialDisk",
                                           "_gluBeginCurve", "_gluEndCurve", "_gluBeginSurface", "_gluEndSurface",
                                           "_gluNurbsCurve", "_gluNurbsSurface", "_gluPwlCurve", "_gluBeginTrim", "_gluEndTrim"};
    size_t length = strlen(name);
    if (length > 3 && !strcmp(name + length - 3, "CTX")) return 0;
    for (size_t k = 0; k < sizeof(prefixes) / sizeof(prefixes[0]); ++k)
        if (!strncmp(name, prefixes[k], strlen(prefixes[k]))) return 1;
    return 0;
}
#endif

enum { TABLE_SIZE = 32768, SLAB_ENTRIES = 1024 };

static struct entry *table[TABLE_SIZE];
static struct entry *slab;
static unsigned slab_left;
static struct stub *stubs;
static uint32_t stub_count;
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static uint32_t data_cursor = RUNTIME_DATA + 0x100;
static int missing_stop;
static int report_unused;
static bridge_check_fn check_fn;

static uint32_t hash(const char *name)
{
    uint32_t h = 2166136261u;
    for (; *name; ++name) h = (h ^ (uint8_t)*name) * 16777619u;
    return h & (TABLE_SIZE - 1);
}

static struct entry *find_in(uint32_t h, const char *name)
{
    for (struct entry *e = table[h]; e; e = e->next) {
        if (!strcmp(e->name, name)) return e;
    }
    return NULL;
}

static struct entry *find(const char *name)
{
    return find_in(hash(name), name);
}

static int host_registered;

static struct entry *insert_at(uint32_t h, const char *name, const struct bridge_def *def)
{
    if (!slab_left) {
        slab = calloc(SLAB_ENTRIES, sizeof(*slab));
        if (!slab) s32_fatal("out of memory in the bridge table");
        slab_left = SLAB_ENTRIES;
    }
    struct entry *e = slab++;
    --slab_left;
    e->name = name;
    e->def = def;
    e->core = !host_registered;
    e->next = table[h];
    table[h] = e;
    return e;
}

static struct entry *insert(const char *name, const struct bridge_def *def)
{
    char *copy = strdup(name);
    if (!copy) s32_fatal("out of memory in the bridge table");
    return insert_at(hash(copy), copy, def);
}

void bridge_register(const struct bridge_def *defs, size_t count)
{
    s32_lock(&lock);
    for (size_t k = 0; k < count; ++k) {
        uint32_t h = hash(defs[k].name);
        struct entry *e = find_in(h, defs[k].name);
        if (!e) insert_at(h, defs[k].name, &defs[k]);
        else if (!e->core || !host_registered || !e->def) e->def = &defs[k];
    }
    s32_unlock(&lock);
}

static void unbridge_listed(void);

static void add_host_bridges(void)
{
    if (host_registered) return;
    host_registered = 1;
    s32_host_open()->register_bridges();
    unbridge_listed();
}

uint32_t bridge_data_alloc(uint32_t size)
{
    uint32_t aligned = (size + 15) & ~15u;
    uint32_t address = __atomic_fetch_add(&data_cursor, aligned, __ATOMIC_RELAXED);
    if (address + aligned > RUNTIME_DATA + RUNTIME_DATA_SIZE) return gcalloc(1, size);
    memset(g2h(address), 0, size);
    return address;
}

void bridge_upp_new(struct gcall *c) { c->eax = c->args[0]; }
void bridge_upp_dispose(struct gcall *c) { (void)c; }

static void invoke_upp(struct gcall *c, unsigned words)
{
    uint64_t result = c->args[words] ? cpu_call(c->args[words], c->args, words) : 0;
    c->eax = (uint32_t)result;
    c->edx = (uint32_t)(result >> 32);
}

void bridge_upp_invoke0(struct gcall *c) { invoke_upp(c, 0); }
void bridge_upp_invoke1(struct gcall *c) { invoke_upp(c, 1); }
void bridge_upp_invoke2(struct gcall *c) { invoke_upp(c, 2); }
void bridge_upp_invoke3(struct gcall *c) { invoke_upp(c, 3); }
void bridge_upp_invoke4(struct gcall *c) { invoke_upp(c, 4); }
void bridge_upp_invoke5(struct gcall *c) { invoke_upp(c, 5); }
void bridge_upp_invoke6(struct gcall *c) { invoke_upp(c, 6); }
void bridge_upp_invoke7(struct gcall *c) { invoke_upp(c, 7); }

int s32_trace_gate = 1;
static void trace_params(const char *name, struct gcall *c);

static int draw_filtering;

static int draw_filter(const char *name, struct gcall *c)
{
    static int on = -1, deny;
    static unsigned list[64], count, current;
    if (on < 0) {
        const char *text = getenv("S32_DRAW_ONLY_FP");
        on = text != NULL;
        if (text && *text == '-') {
            deny = 1;
            ++text;
        }
        while (text && *text && count < 64) {
            list[count++] = (unsigned)strtoul(text, (char **)&text, 0);
            if (*text == ',') ++text;
        }
    }
    if (!on) return 0;
    if (!strcmp(name, "_glBindProgramARB") && c->args[0] == 0x8804) current = c->args[1];
    if (!s32_trace_gate || strncmp(name, "_glDraw", 7)) return 0;
    int listed = 0;
    for (unsigned k = 0; k < count; ++k) listed |= list[k] == current;
    return deny ? listed : !listed;
}
static void trace_result(const char *name, struct gcall *c);

static int traced_name(const char *name)
{
    static char **filters;
    static int loaded;
    if (!loaded) {
        loaded = 1;
        if (getenv("S32_TRACE_FRAME") || getenv("S32_TRACE_AT")) s32_trace_gate = 0;
        draw_filtering = getenv("S32_DRAW_ONLY_FP") != NULL;
        const char *text = getenv("S32_TRACE_CALLS");
        if (text && *text) {
            char *list = strdup(text);
            size_t count = 1;
            for (char *p = list; *p; ++p) count += *p == ',';
            filters = calloc(count + 1, sizeof(*filters));
            size_t n = 0;
            for (char *save = NULL, *item = strtok_r(list, ",", &save); item; item = strtok_r(NULL, ",", &save))
                filters[n++] = item;
        }
    }
    for (char **f = filters; f && *f; ++f) {
        if (strstr(name, *f)) return 1;
    }
    return 0;
}

static void set_function(uint32_t id, bridge_fn fn)
{
    stubs[id].plain = !stubs[id].traced && !stubs[id].gl && !stubs[id].glname && !stubs[id].glu;
    __atomic_store_n(&stubs[id].fn, fn, __ATOMIC_RELEASE);
}

static uint32_t new_stub(const char *name, bridge_fn fn, struct entry *e)
{
    uint32_t id = stub_count;
    if (id >= STUB_CAPACITY) s32_fatal("bridge stub table is full");
    stubs[id].name = name;
    stubs[id].entry = e;
    stubs[id].traced = traced_name(name);
    stubs[id].gl = gl_class(name);
    stubs[id].glname = !strncmp(name, "_gl", 3) && name[3] >= 'A' && name[3] <= 'Z';
#ifdef S32_MGL
    int deferred = 0;
    stubs[id].glu = draws_through_glu(name);
    stubs[id].alt = stubs[id].glname ? s32_host_open()->mgl_bridge(name, &deferred) : NULL;
    stubs[id].alt_deferred = deferred;
    stubs[id].alt_invalidate = stubs[id].glname && strstr(name, "Delete") != NULL;
#endif
    set_function(id, fn);
    __atomic_store_n(&stub_count, id + 1, __ATOMIC_RELEASE);
    uint32_t address = STUB_BASE + id * STUB_SIZE;
    cpu_write_stub(address, id);
    return address;
}

struct failure_value {
    const char *name;
    char code;
};

#include "failure_values.h"

static int canonical_name(const char *name, char *out, size_t size);

static char failure_code(const char *name)
{
    char canonical[512];
    if (canonical_name(name, canonical, sizeof(canonical))) name = canonical;
    size_t low = 0, high = sizeof(failure_values) / sizeof(failure_values[0]);
    while (low < high) {
        size_t mid = (low + high) / 2;
        int order = strcmp(failure_values[mid].name, name);
        if (!order) return failure_values[mid].code;
        if (order < 0) low = mid + 1;
        else high = mid;
    }
    return 0;
}

struct wanted {
    const char *name;
    const char *library;
};

static void find_library(const struct gimage *image, const char *name, const char *library, int weak, void *context)
{
    struct wanted *wanted = context;
    if (!wanted->library && !strcmp(name, wanted->name)) wanted->library = library;
}

static const char *library_wanted(const char *name, uint32_t caller)
{
    struct wanted wanted = {name, NULL};
    const struct gimage *image = loader_image_at(caller);
    if (image) loader_each_undefined(image, find_library, &wanted);
    return wanted.library && *wanted.library ? wanted.library : NULL;
}

static void missing_function(struct gcall *c)
{
    const char *name = stubs[c->id].name;
    uint32_t offset = 0;
    const char *caller = loader_symbol_for(c->ret, &offset);
    if (s32_record_missing(name)) s32_record_missing_library(name, library_wanted(name, c->ret));
    if (!missing_stop) {
        static unsigned char reported[STUB_CAPACITY / 8];
        char code = failure_code(name);
        if (!(__atomic_fetch_or(&reported[c->id / 8], (unsigned char)(1u << (c->id % 8)), __ATOMIC_RELAXED) &
              (1u << (c->id % 8)))) {
            s32_warn("unimplemented function %s called from 0x%08x (%s+0x%x); it reports failure", name, c->ret,
                     caller ? caller : "?", offset);
        }
        c->eax = 0;
        c->edx = 0;
        switch (code) {
        case 'e': c->eax = (uint32_t)-4; break;
        case 'g': c->eax = 1000; break;
        case 'k': c->eax = 5; break;
        case 'i': c->eax = 0xe00002c7u; break;
        case 'f': RD(c, 0.0); break;
        case 's':
            c->pop = 4;
            c->eax = c->args[0];
            break;
        }
        return;
    }
    fflush(stdout);
    s32_error("unimplemented function %s called from 0x%08x (%s+0x%x)", name, c->ret,
              caller ? caller : "?", offset);
    s32_error("unset S32_MISSING to have unimplemented functions report failure instead");
    fflush(stderr);
    _exit(70);
}

static void materialize(struct entry *e)
{
    if (e->address) return;
    if (e->def && e->def->fn) {
        e->address = new_stub(e->name, e->def->fn, e);
    } else if (e->def) {
        e->address = bridge_data_alloc(e->def->data_size ? e->def->data_size : 4);
        if (e->def->data_init) e->def->data_init(e->address);
    } else {
        e->missing = 1;
        e->address = new_stub(e->name, missing_function, e);
    }
}

static int canonical_name(const char *name, char *out, size_t size)
{
    const char *dollar = strchr(name, '$');
    if (!dollar) return 0;
    size_t base = (size_t)(dollar - name);
    if (base + 1 >= size) return 0;
    memcpy(out, name, base);
    size_t length = base;
    const char *p = dollar;
    while (*p == '$') {
        const char *next = strchr(p + 1, '$');
        size_t part = next ? (size_t)(next - p) : strlen(p);
        if (part == 8 && !strncmp(p, "$INODE64", 8)) {
            if (length + part + 1 >= size) return 0;
            memcpy(out + length, p, part);
            length += part;
        }
        p += part;
    }
    out[length] = '\0';
    return strcmp(out, name) != 0;
}

void bridge_set_check(bridge_check_fn fn)
{
    check_fn = fn;
}

static struct entry *canonical_entry(const char *name)
{
    char canonical[512];
    struct entry *e = canonical_name(name, canonical, sizeof(canonical)) ? find(canonical) : NULL;
    return e && e->def ? e : NULL;
}

/* the bridges that need no framework are looked through first */
static struct entry *find_bridge(const char *name)
{
    struct entry *e = find(name);
    if (host_registered || (e && (e->def || e->address)) || canonical_entry(name)) return e;
    s32_debug("bridge: %s needs the host library", name);
    add_host_bridges();
    return find(name);
}

static int provides(const char *name)
{
    struct entry *e = find_bridge(name);
    if ((e && (e->def || (e->address && !e->missing))) || canonical_entry(name)) return 1;
    return s32_host_open()->is_constant(name);
}

/* what the program looked for and may do without, for the report when it calls an empty pointer after all */
static struct { char name[64]; } not_found[24];
static unsigned not_found_count;

void bridge_not_found(const char *name)
{
    unsigned count = __atomic_load_n(&not_found_count, __ATOMIC_ACQUIRE);
    for (unsigned k = 0; k < count && k < 24; ++k)
        if (!strncmp(not_found[k].name, name, sizeof(not_found[k].name) - 1)) return;
    unsigned at = __atomic_fetch_add(&not_found_count, 1, __ATOMIC_ACQ_REL);
    if (at < 24) snprintf(not_found[at].name, sizeof(not_found[at].name), "%s", name);
    else __atomic_store_n(&not_found_count, 24, __ATOMIC_RELEASE);
}

void bridge_print_not_found(FILE *to)
{
    unsigned count = __atomic_load_n(&not_found_count, __ATOMIC_ACQUIRE);
    for (unsigned k = 0; k < count && k < 24; ++k) fprintf(to, "%s%s", k ? " " : "  looked for and not found: ", not_found[k].name);
    if (count) fprintf(to, "\n");
}

static uint32_t resolve(const char *name, const char *library, int weak, int called)
{
    if (check_fn) {
        s32_lock(&lock);
        int provided = provides(name);
        s32_unlock(&lock);
        check_fn(name, library, weak, provided);
        return provided || !weak ? STUB_BASE : 0;
    }
    s32_lock(&lock);
    struct entry *e = find_bridge(name);
    if (!e || !e->def) {
        struct entry *base = canonical_entry(name);
        if (base) {
            materialize(base);
            if (!e) e = insert(name, base->def);
            e->def = base->def;
            e->address = base->address;
        }
    }
    if (!e) {
        int function = called || !strncmp(name, "___", 3);
        uint32_t constant = function ? 0 : s32_host_open()->recorded_constant(name);
        if (!constant && !function) constant = s32_host_open()->string_constant(name);
        if (constant) {
            e = insert(name, NULL);
            e->address = constant;
        } else if (weak) {
            s32_unlock(&lock);
            bridge_not_found(name);
            return 0;
        } else {
            e = insert(name, NULL);
            s32_debug("bridge: no implementation of %s (%s)", name, library ? library : "?");
        }
    }
    materialize(e);
    e->used = 1;
    uint32_t address = e->address;
    s32_unlock(&lock);
    return address;
}

uint32_t bridge_resolve(const char *name, const char *library, int weak)
{
    return resolve(name, library, weak, 0);
}

static void deferred_function(struct gcall *c)
{
    s32_lock(&lock);
    add_host_bridges();
    struct entry *e = stubs[c->id].entry;
    if (stubs[c->id].fn == deferred_function) {
        e->missing = !e->def || !e->def->fn;
        set_function(c->id, e->missing ? missing_function : e->def->fn);
    }
    s32_unlock(&lock);
    bridge_dispatch(c->id, c);
}

/* For a slot that is only called. With later set, a function that needs the host library opens it at the first call. */
uint32_t bridge_resolve_call(const char *name, const char *library, int weak, int later)
{
    s32_lock(&lock);
    struct entry *e = find(name);
    uint32_t address = 0;
    if (!later || check_fn || host_registered || (e && (e->def || e->address)) || canonical_entry(name)) {
        address = resolve(name, library, weak, 1);
    } else if (!weak) {
        e = insert(name, NULL);
        e->used = 1;
        address = e->address = new_stub(e->name, deferred_function, e);
    }
    s32_unlock(&lock);
    return address;
}

void bridge_need_host(void)
{
    if (check_fn) return;
    s32_lock(&lock);
    add_host_bridges();
    s32_unlock(&lock);
}

uint32_t bridge_fail_soft(const char *name)
{
    return check_fn ? 0 : resolve(name, NULL, 0, 1);
}

/* also settles a function that so far waits for its first call */
static struct entry *look_up(const char *name)
{
    struct entry *e = find_bridge(name);
    if (e && !e->def && !e->missing && !host_registered) add_host_bridges();
    return e;
}

uint32_t bridge_lookup(const char *name)
{
    s32_lock(&lock);
    struct entry *e = look_up(name);
    if (!e || !e->def) e = canonical_entry(name);
    uint32_t address = 0;
    if (e) {
        materialize(e);
        address = e->address;
    }
    s32_unlock(&lock);
    return address;
}

bridge_fn bridge_function(const char *name)
{
    s32_lock(&lock);
    struct entry *e = look_up(name);
    bridge_fn fn = e && e->def ? e->def->fn : NULL;
    s32_unlock(&lock);
    return fn;
}

/* runs another bridge on this call's arguments */
void bridge_forward(const char *name, uint32_t *id, struct gcall *c)
{
    if (!*id) *id = (bridge_lookup(name) - STUB_BASE) / STUB_SIZE;
    c->id = *id;
    stubs[*id].fn(c);
}

static uint32_t general_work(void *opaque)
{
    struct gcall *c = opaque;
    bridge_dispatch(c->id, c);
    return c->eax;
}

/* what a leaf does that finds it can't take the short way */
uint32_t bridge_leaf_general(const char *name, uint32_t *id, const uint32_t *args)
{
    if (!*id) *id = (bridge_lookup(name) - STUB_BASE) / STUB_SIZE;
    s32_host_fpcr();
    interp_bridge_return(args[-1]);
    struct gcall c = {.args = (uint32_t *)(uintptr_t)args, .sp = h2g(args) - 4, .ret = args[-1], .id = *id};
    return cpu_leaf_work(general_work, &c);
}

int bridge_imported(const char *name)
{
    s32_lock(&lock);
    struct entry *e = find(name);
    int used = e && e->used;
    s32_unlock(&lock);
    return used;
}

uint32_t bridge_callback(bridge_fn fn, const char *label)
{
    s32_lock(&lock);
    uint32_t address = new_stub(label, fn, NULL);
    s32_unlock(&lock);
    return address;
}

int bridge_known(uint32_t id) { return id < __atomic_load_n(&stub_count, __ATOMIC_ACQUIRE); }

const char *bridge_name(uint32_t id)
{
    return id < stub_count ? stubs[id].name : "?";
}

const char *bridge_current_name(const struct gcall *c)
{
    return bridge_name(c->id);
}

static uint64_t *profile_counts, *wait_counts; /* wait_counts: calls that waited for the gl worker */

static bridge_leaf_fn find_leaf(const struct bridge_leaf *leaves, unsigned count, bridge_fn fn)
{
    for (unsigned k = 0; k < count; ++k)
        if (leaves[k].fn == fn) return leaves[k].leaf;
    return NULL;
}

/* The leaf form of a bridge, for calls that need no gcall. Profiled and traced bridges have none. */
bridge_leaf_fn bridge_leaf(uint32_t id)
{
    if (id >= __atomic_load_n(&stub_count, __ATOMIC_ACQUIRE) || profile_counts || stubs[id].traced) return NULL;
    if (stubs[id].glname && draw_filtering) return NULL;
#ifdef S32_MGL
    if (s32_mgl_enabled && stubs[id].glname) return s32_host ? s32_host->mgl_leaf(stubs[id].name) : NULL;
#endif
    bridge_leaf_fn leaf = find_leaf(bridge_leaves, bridge_leaf_count, stubs[id].fn);
    if (!leaf) leaf = find_leaf(bridge_low_leaves, bridge_low_leaf_count, stubs[id].fn);
    if (!leaf) leaf = find_leaf(bridge_thread_leaves, bridge_thread_leaf_count, stubs[id].fn);
    if (!leaf) leaf = find_leaf(bridge_math_leaves, bridge_math_leaf_count, stubs[id].fn);
    if (!leaf && s32_host) leaf = find_leaf(s32_host->gl_leaves, *s32_host->gl_leaf_count, stubs[id].fn);
    if (!leaf && s32_host) leaf = find_leaf(s32_host->cgl_leaves, *s32_host->cgl_leaf_count, stubs[id].fn);
    if (!leaf && s32_host) leaf = find_leaf(s32_host->objc_leaves, *s32_host->objc_leaf_count, stubs[id].fn);
    return leaf;
}

/* whether page zero is as closed to the bridge as to the program's own code */
int bridge_faults_low(uint32_t id)
{
    return bridge_leaf(id) && !find_leaf(bridge_low_leaves, bridge_low_leaf_count, stubs[id].fn);
}

enum bridge_code bridge_code(uint32_t id)
{
    if (!bridge_leaf(id)) return BC_NONE;
    for (unsigned k = 0; k < bridge_coded_count; ++k)
        if (bridge_coded[k].fn == stubs[id].fn) return bridge_coded[k].code;
    return BC_NONE;
}

uint64_t (*bridge_wide_leaf(uint32_t id))(const uint32_t *args)
{
    if (id >= __atomic_load_n(&stub_count, __ATOMIC_ACQUIRE) || profile_counts || stubs[id].traced) return NULL;
    for (unsigned k = 0; k < bridge_wide_leaf_count; ++k)
        if (bridge_wide_leaves[k].fn == stubs[id].fn) return bridge_wide_leaves[k].leaf;
    for (unsigned k = 0; k < bridge_math_wide_leaf_count; ++k)
        if (bridge_math_wide_leaves[k].fn == stubs[id].fn) return bridge_math_wide_leaves[k].leaf;
    return NULL;
}

static int compare_counts(void *counts, const void *a, const void *b)
{
    uint64_t x = ((uint64_t *)counts)[*(const uint32_t *)a], y = ((uint64_t *)counts)[*(const uint32_t *)b];
    return y > x ? 1 : y < x ? -1 : 0;
}

struct profile {
    uint64_t *counts;
    double period;
    const char *title;
};

static void *profile_main(void *opaque)
{
    struct profile profile = *(struct profile *)opaque;
    uint64_t *counts = profile.counts;
    double period = profile.period;
    free(opaque);
    for (unsigned round = 1;; ++round) {
        usleep((useconds_t)(period * 1e6));
        uint32_t count = __atomic_load_n(&stub_count, __ATOMIC_ACQUIRE);
        uint32_t *order = malloc(sizeof(uint32_t) * (count ? count : 1));
        for (uint32_t k = 0; k < count; ++k) order[k] = k;
        qsort_r(order, count, sizeof(uint32_t), counts, compare_counts);
        fprintf(stderr, "32silicon: %s after %.1f s:\n", profile.title, period * round);
        for (uint32_t k = 0; k < count && k < 25 && counts[order[k]]; ++k) {
            fprintf(stderr, "  %10llu  %s\n", (unsigned long long)counts[order[k]], stubs[order[k]].name);
        }
        free(order);
    }
    return NULL;
}

static uint64_t *start_counting(const char *variable, const char *title)
{
    const char *text = getenv(variable);
    if (!text || atof(text) <= 0) return NULL;
    struct profile *profile = malloc(sizeof(*profile));
    uint64_t *counts = profile->counts = calloc(STUB_CAPACITY, sizeof(*counts));
    profile->period = atof(text);
    profile->title = title;
    pthread_t thread;
    if (pthread_create(&thread, NULL, profile_main, profile) == 0) pthread_detach(thread);
    return counts;
}

static void start_profile(void)
{
    profile_counts = start_counting("S32_IMPORT_PROFILE", "import profile");
    wait_counts = start_counting("S32_MGL_WAITS", "calls that waited for the gl worker");
}

static void __attribute__((noinline)) dispatch_special(uint32_t id, struct gcall *c)
{
    if (id >= __atomic_load_n(&stub_count, __ATOMIC_ACQUIRE)) {
        s32_fatal("call through an unassigned bridge stub %u from 0x%08x", id, c->ret);
    }
    bridge_fn fn = stubs[id].fn;
    int post = 0, glu = 0;
    if (__builtin_expect(draw_filtering, 0) && stubs[id].glname && draw_filter(stubs[id].name, c)) return;
#ifdef S32_MGL
    if (__builtin_expect(s32_mgl_enabled, 0) && stubs[id].glname && s32_host->mgl_sync()) {
        fn = stubs[id].alt ? stubs[id].alt : s32_host->mgl_missing;
        if (!stubs[id].alt_deferred && s32_host->mgl_presync()) post = 1 + stubs[id].alt_invalidate;
    } else if (__builtin_expect(stubs[id].glu, 0) && s32_mgl_enabled && s32_host->mgl_sync()) {
        glu = 1;
        post = s32_host->mgl_presync();
    } else
#endif
    if (stubs[id].gl) {
        if (stubs[id].gl == GL_DRAWS) s32_host->gl_drawn();
        else s32_gl_changed();
    }
    if (__builtin_expect(wait_counts != NULL, 0) && post) __atomic_fetch_add(&wait_counts[id], 1, __ATOMIC_RELAXED);
    if (__builtin_expect(profile_counts != NULL, 0)) __atomic_fetch_add(&profile_counts[id], 1, __ATOMIC_RELAXED);
    if (__builtin_expect(stubs[id].traced, 0) && s32_trace_gate) {
        fprintf(stderr, "32silicon: call %s(%08x, %08x, %08x, %08x, %08x) from 0x%08x\n", stubs[id].name, c->args[0],
                c->args[1], c->args[2], c->args[3], c->args[4], c->ret);
        if (getenv("S32_TRACE_PARAMS")) trace_params(stubs[id].name, c);
        if (glu) s32_mgl_glu(c, fn);
        else fn(c);
#ifdef S32_MGL
        if (post) s32_host->mgl_postsync(post > 1);
#endif
        if (getenv("S32_TRACE_PARAMS")) trace_result(stubs[id].name, c);
        fprintf(stderr, "32silicon: call %s -> %08x\n", stubs[id].name, c->eax);
        return;
    }
    if (__builtin_expect(glu, 0)) s32_mgl_glu(c, fn);
    else fn(c);
#ifdef S32_MGL
    if (post) s32_host->mgl_postsync(post > 1);
#else
    (void)post;
#endif
}

void bridge_dispatch(uint32_t id, struct gcall *c)
{
    if (__builtin_expect(id < __atomic_load_n(&stub_count, __ATOMIC_ACQUIRE) && stubs[id].plain && !profile_counts, 1)) stubs[id].fn(c);
    else dispatch_special(id, c);
}

static void trace_floats(unsigned first, const float *v, unsigned count)
{
    for (unsigned k = 0; k < count; ++k)
        fprintf(stderr, "32silicon:   [%u] %g %g %g %g\n", first + k, v[4 * k], v[4 * k + 1], v[4 * k + 2], v[4 * k + 3]);
}

static void trace_params(const char *name, struct gcall *c)
{
    if (!strcmp(name, "_glProgramLocalParameters4fvEXT") || !strcmp(name, "_glProgramEnvParameters4fvEXT"))
        trace_floats(c->args[1], gp(c->args[3]), c->args[2]);
    else if (!strcmp(name, "_glProgramLocalParameter4fvARB") || !strcmp(name, "_glProgramEnvParameter4fvARB"))
        trace_floats(c->args[1], gp(c->args[2]), 1);
    else if (!strcmp(name, "_glReadPixels"))
        fprintf(stderr, "32silicon:   type %08x pixels %08x\n", c->args[5], c->args[6]);
}

static void trace_result(const char *name, struct gcall *c)
{
    if (!strcmp(name, "_glReadPixels") && c->args[6] && c->args[5] == 0x1406) trace_floats(0, gp(c->args[6]), 1);
    if (!strcmp(name, "_glReadPixels") && c->args[6] && c->args[5] == 0x140b) {
        const __fp16 *h = gp(c->args[6]);
        fprintf(stderr, "32silicon:   half %g %g %g %g\n", (float)h[0], (float)h[1], (float)h[2], (float)h[3]);
    }
}

void bridge_list(FILE *out)
{
    add_host_bridges();
    for (unsigned k = 0; k < TABLE_SIZE; ++k) {
        for (struct entry *e = table[k]; e; e = e->next) {
            if (e->def) fprintf(out, "%s\n", e->name);
        }
    }
}

void bridge_report_unused(void)
{
    if (!report_unused) return;
    unsigned missing = 0;
    for (unsigned k = 0; k < TABLE_SIZE; ++k) {
        for (struct entry *e = table[k]; e; e = e->next) {
            if (e->missing && e->used) {
                fprintf(stderr, "32silicon: unresolved import %s\n", e->name);
                ++missing;
            }
        }
    }
    fprintf(stderr, "32silicon: %u unresolved imports\n", missing);
}

uint32_t guest_errno_address(void)
{
    struct gthread *t = gthread_attach();
    return t->errno_cell;
}

void guest_set_errno(int value)
{
    gw32(guest_errno_address(), (uint32_t)bridge_errno_to_guest(value));
}

int guest_errno_value(void)
{
    return (int)gr32(guest_errno_address());
}

int bridge_errno_to_guest(int host)
{
    return host;
}

static void unbridge_listed(void)
{
    const char *text = getenv("S32_UNBRIDGE");
    if (!text || !*text) return;
    char *list = strdup(text);
    for (char *save = NULL, *item = strtok_r(list, ",", &save); item; item = strtok_r(NULL, ",", &save)) {
        struct entry *e = find(item);
        if (e && !e->address) e->def = NULL;
    }
    free(list);
}

void bridge_libc_rest_register(void);
void bridge_libc_newer_register(void);
void bridge_dl_register(void);
void bridge_system_log_register(void);
void bridge_launch_register(void);
void bridge_directories_register(void);
void bridge_login_records_register(void);
void bridge_databases_register(void);
void bridge_system_rest_register(void);
void bridge_macho_register(void);

void bridge_init(void)
{
    stubs = calloc(STUB_CAPACITY, sizeof(*stubs));
    if (!stubs) s32_fatal("out of memory for bridge stubs");
    const char *missing = getenv("S32_MISSING");
    missing_stop = missing && !strcmp(missing, "stop");
    report_unused = getenv("S32_REPORT_IMPORTS") != NULL;
    start_profile();
    s32_fork_lock(&lock, 1);
    handles_init();
    s32_show_memory();
    bridge_libc_register();
    bridge_malloc_register();
    bridge_stdio_register();
    bridge_system_register();
    bridge_pthread_register();
    bridge_math_register();
    bridge_cxx_register();
    bridge_posix_register();
    bridge_gcd_register();
    bridge_longdouble_register();
    bridge_signals_register();
    bridge_exceptions_register();
    bridge_process_register();
    bridge_mach_more_register();
    bridge_system_calls_register();
    bridge_files_more_register();
    bridge_attrlist_register();
    bridge_net_more_register();
    bridge_stdio_more_register();
    bridge_libc_more_register();
    bridge_libc_rest_register();
    bridge_libc_newer_register();
    bridge_directories_register();
    bridge_dl_register();
    bridge_system_log_register();
    bridge_launch_register();
    bridge_login_records_register();
    bridge_databases_register();
    bridge_system_rest_register();
    bridge_macho_register();
    unbridge_listed();
}
