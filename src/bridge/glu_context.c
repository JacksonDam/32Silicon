#include <OpenGL/OpenGL.h>
#include <pthread.h>
#include <stdlib.h>

#include "bridge.h"
#include "glcontext.h"

/* GLU for a context that need not be the current one */

struct owner {
    uint32_t object, context;
    struct owner *next;
};

static struct owner *owners;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t stub_id(const char *name) { return (bridge_lookup(name) - STUB_BASE) / STUB_SIZE; }

static void dispatch_in(uint32_t context, uint32_t id, struct gcall *c)
{
    CGLContextObj before = CGLGetCurrentContext();
    struct cgl_ctx *ctx = s32_cgl_from_guest(context);
    int switched = ctx && s32_cgl_host(ctx) != before;
    if (switched) s32_cgl_make_current(ctx);
    bridge_dispatch(id, c);
    if (!switched) return;
    struct cgl_ctx *back = before ? s32_cgl_from_host(before) : NULL;
    if (back) {
        s32_cgl_make_current(back);
    } else {
        s32_cgl_make_current(NULL);
        if (before) CGLSetCurrentContext(before);
    }
}

#define IN_CONTEXT(name) \
    BRIDGE(b_##name##CTX) \
    { \
        static uint32_t id; \
        if (!id) id = stub_id("_" #name); \
        struct gcall plain = *c; \
        plain.args = c->args + 1; \
        plain.id = id; \
        dispatch_in(A(c, 0), id, &plain); \
        c->eax = plain.eax; \
    }

IN_CONTEXT(gluBuild1DMipmapLevels)
IN_CONTEXT(gluBuild2DMipmapLevels)
IN_CONTEXT(gluBuild2DMipmaps)
IN_CONTEXT(gluBuild3DMipmapLevels)
IN_CONTEXT(gluBuild3DMipmaps)
IN_CONTEXT(gluLookAt)
IN_CONTEXT(gluNewNurbsRenderer)
IN_CONTEXT(gluNewQuadric)
IN_CONTEXT(gluOrtho2D)
IN_CONTEXT(gluPerspective)
IN_CONTEXT(gluPickMatrix)
IN_CONTEXT(gluScaleImage)

/* quadrics and nurbs draw where they were made */
static void remember(uint32_t object)
{
    uint32_t context = s32_cgl_guest_context(CGLGetCurrentContext());
    if (!object || !context) return;
    struct owner *o = malloc(sizeof(*o));
    if (!o) return;
    o->object = object;
    o->context = context;
    pthread_mutex_lock(&lock);
    o->next = owners;
    owners = o;
    pthread_mutex_unlock(&lock);
}

static void forget(uint32_t object)
{
    pthread_mutex_lock(&lock);
    struct owner **at = &owners;
    while (*at && (*at)->object != object) at = &(*at)->next;
    struct owner *o = *at;
    if (o) *at = o->next;
    pthread_mutex_unlock(&lock);
    free(o);
}

static uint32_t context_of(uint32_t object)
{
    uint32_t context = 0;
    pthread_mutex_lock(&lock);
    for (struct owner *o = owners; o && !context; o = o->next)
        if (o->object == object) context = o->context;
    pthread_mutex_unlock(&lock);
    return context;
}

#define MADE(name) \
    static bridge_fn plain_##name; \
    BRIDGE(b_##name) { plain_##name(c); remember(c->eax); }
#define GONE(name) \
    static bridge_fn plain_##name; \
    BRIDGE(b_##name) { forget(A(c, 0)); plain_##name(c); }
#define DRAWS(name) \
    static bridge_fn plain_##name; \
    BRIDGE(b_##name) \
    { \
        uint32_t context = context_of(A(c, 0)); \
        CGLContextObj host = context ? s32_cgl_host_context(context) : NULL; \
        if (host && host != CGLGetCurrentContext()) dispatch_in(context, c->id, c); \
        else plain_##name(c); \
    }

MADE(gluNewQuadric)
MADE(gluNewNurbsRenderer)
GONE(gluDeleteQuadric)
GONE(gluDeleteNurbsRenderer)
DRAWS(gluSphere)
DRAWS(gluCylinder)
DRAWS(gluDisk)
DRAWS(gluPartialDisk)
DRAWS(gluBeginCurve)
DRAWS(gluEndCurve)
DRAWS(gluNurbsCurve)
DRAWS(gluBeginSurface)
DRAWS(gluEndSurface)
DRAWS(gluNurbsSurface)
DRAWS(gluBeginTrim)
DRAWS(gluEndTrim)
DRAWS(gluPwlCurve)

#define CONTEXT(name) BFN("_" #name "CTX", b_##name##CTX)
#define REPLACE(name) {plain_##name = bridge_function("_" #name); static const struct bridge_def def = BFN("_" #name, b_##name); bridge_register(&def, 1);}

/* GL_NV_register_combiners is not in the list of extensions; its functions do nothing */
BRIDGE(b_combiner) { (void)c; }

static const struct bridge_def defs[] = {
    BFN("_glCombinerInputNV", b_combiner),
    BFN("_glCombinerOutputNV", b_combiner),
    BFN("_glCombinerParameterfNV", b_combiner),
    BFN("_glCombinerParameterfvNV", b_combiner),
    BFN("_glCombinerParameteriNV", b_combiner),
    BFN("_glCombinerParameterivNV", b_combiner),
    BFN("_glCombinerStageParameterfvNV", b_combiner),
    BFN("_glFinalCombinerInputNV", b_combiner),
    BFN("_glGetCombinerInputParameterfvNV", b_combiner),
    BFN("_glGetCombinerInputParameterivNV", b_combiner),
    BFN("_glGetCombinerOutputParameterfvNV", b_combiner),
    BFN("_glGetCombinerOutputParameterivNV", b_combiner),
    BFN("_glGetCombinerStageParameterfvNV", b_combiner),
    BFN("_glGetFinalCombinerInputParameterfvNV", b_combiner),
    BFN("_glGetFinalCombinerInputParameterivNV", b_combiner),
    CONTEXT(gluBuild1DMipmapLevels), CONTEXT(gluBuild2DMipmapLevels), CONTEXT(gluBuild2DMipmaps),
    CONTEXT(gluBuild3DMipmapLevels), CONTEXT(gluBuild3DMipmaps), CONTEXT(gluLookAt), CONTEXT(gluNewNurbsRenderer),
    CONTEXT(gluNewQuadric), CONTEXT(gluOrtho2D), CONTEXT(gluPerspective), CONTEXT(gluPickMatrix), CONTEXT(gluScaleImage),
};

void bridge_glu_context_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    REPLACE(gluNewQuadric)
    REPLACE(gluNewNurbsRenderer)
    REPLACE(gluDeleteQuadric)
    REPLACE(gluDeleteNurbsRenderer)
    REPLACE(gluSphere)
    REPLACE(gluCylinder)
    REPLACE(gluDisk)
    REPLACE(gluPartialDisk)
    REPLACE(gluBeginCurve)
    REPLACE(gluEndCurve)
    REPLACE(gluNurbsCurve)
    REPLACE(gluBeginSurface)
    REPLACE(gluEndSurface)
    REPLACE(gluNurbsSurface)
    REPLACE(gluBeginTrim)
    REPLACE(gluEndTrim)
    REPLACE(gluPwlCurve)
}
