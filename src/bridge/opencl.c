#define CL_SILENCE_DEPRECATION
#include <OpenCL/opencl.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#include "bridge.h"
#include "handles.h"
#include "../cpu/cpu.h"
#include "../gmem.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* OpenCL: the framework is loaded when a program first calls it */

#ifdef S32_MGL
extern int s32_mgl_enabled;
#else
enum { s32_mgl_enabled = 0 };
#endif

enum { BAD_SHARE_GROUP = -1000, MOST_WAITS = 64 };

static void *symbol(const char *name)
{
    static void *library;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (!library) library = dlopen("/System/Library/Frameworks/OpenCL.framework/OpenCL", RTLD_LAZY | RTLD_LOCAL);
    pthread_mutex_unlock(&lock);
    return library ? dlsym(library, name) : NULL;
}

#define CL(name) \
    ({ \
        static __typeof__(&name) fn_; \
        if (!fn_) fn_ = (__typeof__(&name))symbol(#name); \
        fn_; \
    })

static void *object(uint32_t handle) { return handle_is_opaque(handle) ? handle_host(handle) : NULL; }
#define OBJECT(c, i) object(A(c, i))

static void give_error(uint32_t address, cl_int error)
{
    if (address) gw32(address, (uint32_t)error);
}

#define CREATED(c, slot, expression) \
    do { \
        cl_int error = CL_SUCCESS; \
        void *made = (expression); \
        give_error(A(c, slot), error); \
        R32(c, made && !error ? handle_for_opaque(made) : 0); \
    } while (0)

/* lists of objects and sizes */

struct waits {
    cl_uint count;
    cl_event *list, inlined[MOST_WAITS];
    cl_event made;
    uint32_t out;
};

static struct waits *waits_in(struct waits *w, struct gcall *c, int first)
{
    w->count = A(c, first);
    w->list = NULL;
    w->made = NULL;
    w->out = A(c, first + 2);
    uint32_t from = A(c, first + 1);
    if (from && w->count) {
        w->list = w->count <= MOST_WAITS ? w->inlined : malloc(w->count * sizeof(*w->list));
        for (cl_uint k = 0; k < w->count; ++k) w->list[k] = object(gr32(from + 4 * k));
    }
    return w;
}

#define WAITS(w) (w)->count, (w)->list, (w)->out ? &(w)->made : NULL

static uint32_t waits_done(struct waits *w, cl_int error)
{
    if (w->out && !error) gw32(w->out, w->made ? handle_for_opaque(w->made) : 0);
    if (w->list != w->inlined) free(w->list);
    return (uint32_t)error;
}

static const size_t *sizes_in(uint32_t from, unsigned count, size_t *out)
{
    if (!from) return NULL;
    for (unsigned k = 0; k < count && k < 3; ++k) out[k] = gr32(from + 4 * k);
    return out;
}

static void **objects_in(uint32_t from, uint32_t count)
{
    if (!from || !count) return NULL;
    void **list = calloc(count, sizeof(*list));
    for (uint32_t k = 0; list && k < count; ++k) list[k] = object(gr32(from + 4 * k));
    return list;
}

static void objects_out(uint32_t to, void *const *list, uint32_t count)
{
    for (uint32_t k = 0; to && k < count; ++k) gw32(to + 4 * k, list[k] ? handle_for_opaque(list[k]) : 0);
}

/* questions about objects */

enum kind { RAW, SIZE, OBJECTS, POINTER, PROPERTIES };

static enum kind kind_of(cl_uint name)
{
    switch (name) {
    case CL_DEVICE_MAX_WORK_GROUP_SIZE: case CL_DEVICE_MAX_WORK_ITEM_SIZES: case CL_DEVICE_IMAGE2D_MAX_WIDTH:
    case CL_DEVICE_IMAGE2D_MAX_HEIGHT: case CL_DEVICE_IMAGE3D_MAX_WIDTH: case CL_DEVICE_IMAGE3D_MAX_HEIGHT:
    case CL_DEVICE_IMAGE3D_MAX_DEPTH: case CL_DEVICE_MAX_PARAMETER_SIZE: case CL_DEVICE_PROFILING_TIMER_RESOLUTION:
    case CL_DEVICE_IMAGE_MAX_BUFFER_SIZE: case CL_DEVICE_IMAGE_MAX_ARRAY_SIZE: case CL_DEVICE_PRINTF_BUFFER_SIZE:
    case CL_MEM_SIZE: case CL_MEM_OFFSET: case CL_IMAGE_ELEMENT_SIZE: case CL_IMAGE_ROW_PITCH: case CL_IMAGE_SLICE_PITCH:
    case CL_IMAGE_WIDTH: case CL_IMAGE_HEIGHT: case CL_IMAGE_DEPTH: case CL_IMAGE_ARRAY_SIZE: case CL_PROGRAM_BINARY_SIZES:
    case CL_PROGRAM_NUM_KERNELS: case CL_KERNEL_WORK_GROUP_SIZE: case CL_KERNEL_COMPILE_WORK_GROUP_SIZE:
    case CL_KERNEL_PREFERRED_WORK_GROUP_SIZE_MULTIPLE: case CL_KERNEL_GLOBAL_WORK_SIZE:
    case CL_DEVICE_PARTITION_PROPERTIES: case CL_DEVICE_PARTITION_TYPE:
        return SIZE;
    case CL_DEVICE_PLATFORM: case CL_DEVICE_PARENT_DEVICE: case CL_CONTEXT_DEVICES: case CL_QUEUE_CONTEXT: case CL_QUEUE_DEVICE:
    case CL_MEM_CONTEXT: case CL_MEM_ASSOCIATED_MEMOBJECT: case CL_IMAGE_BUFFER: case CL_SAMPLER_CONTEXT: case CL_PROGRAM_CONTEXT:
    case CL_PROGRAM_DEVICES: case CL_KERNEL_CONTEXT: case CL_KERNEL_PROGRAM: case CL_EVENT_COMMAND_QUEUE: case CL_EVENT_CONTEXT:
    case CL_CGL_DEVICE_FOR_CURRENT_VIRTUAL_SCREEN_APPLE: case CL_CGL_DEVICES_FOR_SUPPORTED_VIRTUAL_SCREENS_APPLE:
        return OBJECTS;
    case CL_MEM_HOST_PTR: return POINTER;
    case CL_CONTEXT_PROPERTIES: return PROPERTIES;
    default: return RAW;
    }
}

typedef cl_int (^question)(size_t size, void *value, size_t *needed);

/* the last three words of a question are the size, the address and where to put the size needed */
static void answer(struct gcall *c, cl_uint name, int first, question ask)
{
    size_t needed = 0;
    cl_int error = ask(0, NULL, &needed);
    if (error) {
        R32(c, (uint32_t)error);
        return;
    }
    uint64_t *value = calloc(1, needed + 8);
    error = needed ? ask(needed, value, NULL) : CL_SUCCESS;
    enum kind kind = kind_of(name);
    size_t words = needed / 8, size = kind == RAW ? needed : words * 4;
    uint32_t *narrow = (uint32_t *)value;
    for (size_t k = 0; !error && kind != RAW && k < words; ++k) {
        uint64_t v = value[k];
        if (kind == SIZE) v = v > UINT32_MAX ? UINT32_MAX : v;
        else if (kind == OBJECTS) v = v ? handle_for_opaque((void *)(uintptr_t)v) : 0;
        else if (kind == POINTER) v = v && h_in_guest((void *)(uintptr_t)v) ? h2g((void *)(uintptr_t)v) : 0;
        else if (k % 2) v = narrow[k - 1] == CL_CONTEXT_PLATFORM && v ? handle_for_opaque((void *)(uintptr_t)v) : 0;
        narrow[k] = (uint32_t)v;
    }
    if (name == CL_DEVICE_EXECUTION_CAPABILITIES) value[0] &= ~(uint64_t)CL_EXEC_NATIVE_KERNEL;
    uint32_t to = A(c, first + 1);
    if (!error && to && A(c, first) < size) error = CL_INVALID_VALUE;
    if (!error && to) memcpy(g2h(to), value, size);
    if (!error && A(c, first + 2)) gw32(A(c, first + 2), (uint32_t)size);
    free(value);
    R32(c, (uint32_t)error);
}

#define ASKS(name, type) \
    BRIDGE(b_##name) \
    { \
        type o = OBJECT(c, 0); \
        cl_uint param = A(c, 1); \
        answer(c, param, 2, ^cl_int(size_t size, void *value, size_t *needed) { return CL(name)(o, param, size, value, needed); }); \
    }

ASKS(clGetPlatformInfo, cl_platform_id)
ASKS(clGetDeviceInfo, cl_device_id)
ASKS(clGetContextInfo, cl_context)
ASKS(clGetCommandQueueInfo, cl_command_queue)
ASKS(clGetMemObjectInfo, cl_mem)
ASKS(clGetImageInfo, cl_mem)
ASKS(clGetSamplerInfo, cl_sampler)
ASKS(clGetKernelInfo, cl_kernel)
ASKS(clGetEventInfo, cl_event)
ASKS(clGetEventProfilingInfo, cl_event)
ASKS(clGetGLTextureInfo, cl_mem)

BRIDGE(b_clGetProgramBuildInfo)
{
    cl_program program = OBJECT(c, 0);
    cl_device_id device = OBJECT(c, 1);
    cl_uint param = A(c, 2);
    answer(c, param, 3, ^cl_int(size_t size, void *value, size_t *needed) {
        return CL(clGetProgramBuildInfo)(program, device, param, size, value, needed);
    });
}

BRIDGE(b_clGetKernelWorkGroupInfo)
{
    cl_kernel kernel = OBJECT(c, 0);
    cl_device_id device = OBJECT(c, 1);
    cl_uint param = A(c, 2);
    answer(c, param, 3, ^cl_int(size_t size, void *value, size_t *needed) {
        return CL(clGetKernelWorkGroupInfo)(kernel, device, param, size, value, needed);
    });
}

BRIDGE(b_clGetKernelArgInfo)
{
    cl_kernel kernel = OBJECT(c, 0);
    cl_uint index = A(c, 1), param = A(c, 2);
    answer(c, param, 3, ^cl_int(size_t size, void *value, size_t *needed) {
        return CL(clGetKernelArgInfo)(kernel, index, param, size, value, needed);
    });
}

BRIDGE(b_clGetProgramInfo)
{
    cl_program program = OBJECT(c, 0);
    cl_uint param = A(c, 1);
    if (param != CL_PROGRAM_BINARIES) {
        answer(c, param, 2, ^cl_int(size_t size, void *value, size_t *needed) {
            return CL(clGetProgramInfo)(program, param, size, value, needed);
        });
        return;
    }
    size_t needed = 0;
    cl_int error = CL(clGetProgramInfo)(program, param, 0, NULL, &needed);
    uint32_t count = (uint32_t)(needed / sizeof(void *)), to = A(c, 3);
    if (!error && to && A(c, 2) < 4 * count) error = CL_INVALID_VALUE;
    if (!error && to) {
        unsigned char **binaries = calloc(count + 1, sizeof(*binaries));
        for (uint32_t k = 0; k < count; ++k) binaries[k] = gp(gr32(to + 4 * k));
        error = CL(clGetProgramInfo)(program, param, needed, binaries, NULL);
        free(binaries);
    }
    if (!error && A(c, 4)) gw32(A(c, 4), 4 * count);
    R32(c, (uint32_t)error);
}

/* holding and letting go */

#define COUNTED(retain, release, info, param, type) \
    BRIDGE(b_##retain) { R32(c, (uint32_t)CL(retain)((type)OBJECT(c, 0))); } \
    BRIDGE(b_##release) \
    { \
        type o = OBJECT(c, 0); \
        cl_uint count = 0; \
        if (o && CL(info)(o, param, sizeof(count), &count, NULL) == CL_SUCCESS && count == 1) handle_drop(A(c, 0)); \
        R32(c, (uint32_t)CL(release)(o)); \
    }

COUNTED(clRetainContext, clReleaseContext, clGetContextInfo, CL_CONTEXT_REFERENCE_COUNT, cl_context)
COUNTED(clRetainCommandQueue, clReleaseCommandQueue, clGetCommandQueueInfo, CL_QUEUE_REFERENCE_COUNT, cl_command_queue)
COUNTED(clRetainMemObject, clReleaseMemObject, clGetMemObjectInfo, CL_MEM_REFERENCE_COUNT, cl_mem)
COUNTED(clRetainSampler, clReleaseSampler, clGetSamplerInfo, CL_SAMPLER_REFERENCE_COUNT, cl_sampler)
COUNTED(clRetainProgram, clReleaseProgram, clGetProgramInfo, CL_PROGRAM_REFERENCE_COUNT, cl_program)
COUNTED(clRetainKernel, clReleaseKernel, clGetKernelInfo, CL_KERNEL_REFERENCE_COUNT, cl_kernel)
COUNTED(clRetainEvent, clReleaseEvent, clGetEventInfo, CL_EVENT_REFERENCE_COUNT, cl_event)

/* platforms, devices and contexts */

BRIDGE(b_clGetPlatformIDs)
{
    cl_uint count = 0;
    __typeof__(&clGetPlatformIDs) get = CL(clGetPlatformIDs);
    if (A(c, 1) && !A(c, 0)) {
        R32(c, (uint32_t)CL_INVALID_VALUE);
        return;
    }
    cl_platform_id list[8] = {0};
    cl_int error = get ? get(8, list, &count) : BAD_SHARE_GROUP - 1;
    if (!error) objects_out(A(c, 1), (void **)list, count < A(c, 0) ? count : A(c, 0));
    if (A(c, 2)) gw32(A(c, 2), error ? 0 : count);
    R32(c, (uint32_t)(!A(c, 1) && !A(c, 2) ? CL_INVALID_VALUE : error));
}

BRIDGE(b_clGetDeviceIDs)
{
    cl_uint count = 0;
    cl_device_id list[32] = {0};
    if (A(c, 4) && !A(c, 3)) {
        R32(c, (uint32_t)CL_INVALID_VALUE);
        return;
    }
    __typeof__(&clGetDeviceIDs) get = CL(clGetDeviceIDs);
    cl_int error = get ? get(OBJECT(c, 0), AQ(c, 1), 32, list, &count) : CL_DEVICE_NOT_FOUND;
    if (!error) objects_out(A(c, 4), (void **)list, count < A(c, 3) ? count : A(c, 3));
    if (A(c, 5)) gw32(A(c, 5), error ? 0 : count);
    R32(c, (uint32_t)(!error && !A(c, 4) && !A(c, 5) ? CL_INVALID_VALUE : error));
}

struct notice {
    uint32_t function, user, object;
};

static struct notice *notice(uint32_t function, uint32_t user, uint32_t object)
{
    if (!function) return NULL;
    struct notice *n = malloc(sizeof(*n));
    if (n) *n = (struct notice){function, user, object};
    return n;
}

static void context_message(const char *text, const void *data, size_t size, void *user)
{
    struct notice *n = user;
    uint32_t guest_text = text ? gstrdup(text) : 0, guest_data = data && size ? gmemdup(data, (uint32_t)size) : 0;
    uint32_t args[] = {guest_text, guest_data, (uint32_t)size, n->user};
    cpu_call(n->function, args, 4);
    if (guest_text) gfree(guest_text);
    if (guest_data) gfree(guest_data);
}

/* returns 0 when the properties ask for OpenGL objects that OpenCL cannot reach */
static int properties_in(uint32_t from, cl_context_properties *out, int most)
{
    int n = 0;
    for (; from && n + 3 < most && gr32(from); from += 8, n += 2) {
        out[n] = (int32_t)gr32(from);
        uint32_t value = gr32(from + 4);
        out[n + 1] = (cl_context_properties)(uintptr_t)(object(value) ? object(value) : (void *)(uintptr_t)value);
        if (out[n] == CL_CONTEXT_PROPERTY_USE_CGL_SHAREGROUP_APPLE && s32_mgl_enabled) return 0;
    }
    out[n] = 0;
    return 1;
}

BRIDGE(b_clCreateContext)
{
    cl_context_properties properties[32];
    if (!properties_in(A(c, 0), properties, 32)) {
        give_error(A(c, 5), BAD_SHARE_GROUP);
        R32(c, 0);
        return;
    }
    void **devices = objects_in(A(c, 2), A(c, 1));
    struct notice *n = notice(A(c, 3), A(c, 4), 0);
    CREATED(c, 5, CL(clCreateContext)(A(c, 0) ? properties : NULL, A(c, 1), (cl_device_id *)devices, n ? context_message : NULL, n, &error));
    free(devices);
}

BRIDGE(b_clCreateContextFromType)
{
    cl_context_properties properties[32];
    if (!properties_in(A(c, 0), properties, 32)) {
        give_error(A(c, 5), BAD_SHARE_GROUP);
        R32(c, 0);
        return;
    }
    struct notice *n = notice(A(c, 3), A(c, 4), 0);
    CREATED(c, 5, CL(clCreateContextFromType)(A(c, 0) ? properties : NULL, AQ(c, 1), n ? context_message : NULL, n, &error));
}

BRIDGE(b_clRetainDevice) { R32(c, (uint32_t)CL(clRetainDevice)(OBJECT(c, 0))); }
BRIDGE(b_clReleaseDevice) { R32(c, (uint32_t)CL(clReleaseDevice)(OBJECT(c, 0))); }

BRIDGE(b_clCreateSubDevices)
{
    cl_device_partition_property properties[64] = {0};
    for (int k = 0; A(c, 1) && k < 63 && gr32(A(c, 1) + 4 * k); ++k) properties[k] = (int32_t)gr32(A(c, 1) + 4 * k);
    cl_uint made = 0, most = A(c, 2);
    cl_device_id *list = A(c, 3) && most ? calloc(most, sizeof(*list)) : NULL;
    cl_int error = CL(clCreateSubDevices)(OBJECT(c, 0), A(c, 1) ? properties : NULL, most, list, &made);
    if (!error) objects_out(A(c, 3), (void **)list, list ? (made < most ? made : most) : 0);
    if (!error && A(c, 4)) gw32(A(c, 4), made);
    free(list);
    R32(c, (uint32_t)error);
}

BRIDGE(b_clCreateCommandQueue)
{
    CREATED(c, 4, CL(clCreateCommandQueue)(OBJECT(c, 0), OBJECT(c, 1), AQ(c, 2), &error));
}

BRIDGE(b_clSetCommandQueueProperty)
{
    cl_command_queue_properties old = 0;
    cl_int (*set)(cl_command_queue, cl_command_queue_properties, cl_bool, cl_command_queue_properties *) =
        (cl_int (*)(cl_command_queue, cl_command_queue_properties, cl_bool, cl_command_queue_properties *))symbol("clSetCommandQueueProperty");
    cl_int error = set ? set(OBJECT(c, 0), AQ(c, 1), A(c, 3), &old) : CL_INVALID_QUEUE_PROPERTIES;
    if (!error && A(c, 4)) gw64(A(c, 4), old);
    R32(c, (uint32_t)error);
}

BRIDGE(b_clFlush) { R32(c, (uint32_t)CL(clFlush)(OBJECT(c, 0))); }
BRIDGE(b_clFinish) { R32(c, (uint32_t)CL(clFinish)(OBJECT(c, 0))); }

/* memory */

BRIDGE(b_clCreateBuffer) { CREATED(c, 5, CL(clCreateBuffer)(OBJECT(c, 0), AQ(c, 1), A(c, 3), gp(A(c, 4)), &error)); }

BRIDGE(b_clCreateSubBuffer)
{
    cl_buffer_region region;
    uint32_t from = A(c, 4);
    if (from) region = (cl_buffer_region){gr32(from), gr32(from + 4)};
    CREATED(c, 5, CL(clCreateSubBuffer)(OBJECT(c, 0), AQ(c, 1), A(c, 3), from ? &region : NULL, &error));
}

BRIDGE(b_clCreateImage2D)
{
    CREATED(c, 8, CL(clCreateImage2D)(OBJECT(c, 0), AQ(c, 1), gp(A(c, 3)), A(c, 4), A(c, 5), A(c, 6), gp(A(c, 7)), &error));
}

BRIDGE(b_clCreateImage3D)
{
    CREATED(c, 10, CL(clCreateImage3D)(OBJECT(c, 0), AQ(c, 1), gp(A(c, 3)), A(c, 4), A(c, 5), A(c, 6), A(c, 7), A(c, 8), gp(A(c, 9)), &error));
}

struct __attribute__((packed, aligned(4))) guest_image_desc {
    uint32_t type, width, height, depth, array_size, row_pitch, slice_pitch, mip_levels, samples, buffer;
};

BRIDGE(b_clCreateImage)
{
    cl_image_desc desc = {0};
    if (A(c, 4)) {
        const struct guest_image_desc *g = AP(c, 4);
        desc.image_type = g->type;
        desc.image_width = g->width;
        desc.image_height = g->height;
        desc.image_depth = g->depth;
        desc.image_array_size = g->array_size;
        desc.image_row_pitch = g->row_pitch;
        desc.image_slice_pitch = g->slice_pitch;
        desc.num_mip_levels = g->mip_levels;
        desc.num_samples = g->samples;
        desc.buffer = object(g->buffer);
    }
    CREATED(c, 6, CL(clCreateImage)(OBJECT(c, 0), AQ(c, 1), gp(A(c, 3)), A(c, 4) ? &desc : NULL, gp(A(c, 5)), &error));
}

BRIDGE(b_clGetSupportedImageFormats)
{
    R32(c, (uint32_t)CL(clGetSupportedImageFormats)(OBJECT(c, 0), AQ(c, 1), A(c, 3), A(c, 4), gp(A(c, 5)), gp(A(c, 6))));
}

BRIDGE(b_clCreateSampler) { CREATED(c, 4, CL(clCreateSampler)(OBJECT(c, 0), A(c, 1), A(c, 2), A(c, 3), &error)); }

static void memory_gone(cl_mem memory, void *user)
{
    struct notice *n = user;
    (void)memory;
    uint32_t args[] = {n->object, n->user};
    cpu_call(n->function, args, 2);
    free(n);
}

BRIDGE(b_clSetMemObjectDestructorAPPLE)
{
    struct notice *n = notice(A(c, 1), A(c, 2), A(c, 0));
    cl_int error = n ? CL(clSetMemObjectDestructorAPPLE)(OBJECT(c, 0), memory_gone, n) : CL_INVALID_VALUE;
    if (error) free(n);
    R32(c, (uint32_t)error);
}

BRIDGE(b_clSetMemObjectDestructorCallback)
{
    struct notice *n = notice(A(c, 1), A(c, 2), A(c, 0));
    cl_int error = n ? CL(clSetMemObjectDestructorCallback)(OBJECT(c, 0), memory_gone, n) : CL_INVALID_VALUE;
    if (error) free(n);
    R32(c, (uint32_t)error);
}

BRIDGE(b_clCreateUserEvent) { CREATED(c, 1, CL(clCreateUserEvent)(OBJECT(c, 0), &error)); }
BRIDGE(b_clSetUserEventStatus) { R32(c, (uint32_t)CL(clSetUserEventStatus)(OBJECT(c, 0), (cl_int)A(c, 1))); }

static void event_reached(cl_event event, cl_int status, void *user)
{
    struct notice *n = user;
    (void)event;
    uint32_t args[] = {n->object, (uint32_t)status, n->user};
    cpu_call(n->function, args, 3);
    free(n);
}

BRIDGE(b_clSetEventCallback)
{
    cl_int (*set)(cl_event, cl_int, void (*)(cl_event, cl_int, void *), void *) = (void *)symbol("clSetEventCallback");
    struct notice *n = notice(A(c, 2), A(c, 3), A(c, 0));
    cl_int error = set && n ? set(OBJECT(c, 0), (cl_int)A(c, 1), event_reached, n) : CL_INVALID_VALUE;
    if (error) free(n);
    R32(c, (uint32_t)error);
}

/* programs and kernels */

BRIDGE(b_clCreateProgramWithSource)
{
    uint32_t count = A(c, 1);
    const char **strings = calloc(count + 1, sizeof(*strings));
    size_t *lengths = calloc(count + 1, sizeof(*lengths));
    for (uint32_t k = 0; A(c, 2) && k < count; ++k) {
        strings[k] = gp(gr32(A(c, 2) + 4 * k));
        if (A(c, 3)) lengths[k] = gr32(A(c, 3) + 4 * k);
    }
    CREATED(c, 4, CL(clCreateProgramWithSource)(OBJECT(c, 0), count, A(c, 2) ? strings : NULL, A(c, 3) ? lengths : NULL, &error));
    free(strings);
    free(lengths);
}

BRIDGE(b_clCreateProgramWithBinary)
{
    uint32_t count = A(c, 1);
    const unsigned char **binaries = calloc(count + 1, sizeof(*binaries));
    size_t *lengths = calloc(count + 1, sizeof(*lengths));
    void **devices = objects_in(A(c, 2), count);
    for (uint32_t k = 0; k < count; ++k) {
        if (A(c, 4)) binaries[k] = gp(gr32(A(c, 4) + 4 * k));
        if (A(c, 3)) lengths[k] = gr32(A(c, 3) + 4 * k);
    }
    CREATED(c, 6, CL(clCreateProgramWithBinary)(OBJECT(c, 0), count, (cl_device_id *)devices, A(c, 3) ? lengths : NULL,
                                                 A(c, 4) ? binaries : NULL, gp(A(c, 5)), &error));
    free(devices);
    free(binaries);
    free(lengths);
}

static void program_built(cl_program program, void *user)
{
    struct notice *n = user;
    (void)program;
    uint32_t args[] = {n->object, n->user};
    cpu_call(n->function, args, 2);
    free(n);
}

BRIDGE(b_clBuildProgram)
{
    void **devices = objects_in(A(c, 2), A(c, 1));
    struct notice *n = notice(A(c, 4), A(c, 5), A(c, 0));
    cl_int error = CL(clBuildProgram)(OBJECT(c, 0), A(c, 1), (cl_device_id *)devices, AS(c, 3), n ? program_built : NULL, n);
    free(devices);
    R32(c, (uint32_t)error);
}

BRIDGE(b_clCompileProgram)
{
#if defined(__arm64__)
    /* this one stops the process on Apple silicon, for native programs too */
    R32(c, (uint32_t)CL_COMPILER_NOT_AVAILABLE);
    return;
#endif
    const uint32_t count = A(c, 4);
    void **devices = objects_in(A(c, 2), A(c, 1)), **headers = objects_in(A(c, 5), count);
    const char **names = A(c, 6) && count ? calloc(count, sizeof(*names)) : NULL;
    for (uint32_t k = 0; names && k < count; ++k) names[k] = gp(gr32(A(c, 6) + 4 * k));
    struct notice *n = notice(A(c, 7), A(c, 8), A(c, 0));
    cl_int error = CL(clCompileProgram)(OBJECT(c, 0), A(c, 1), (cl_device_id *)devices, AS(c, 3), count, (cl_program *)headers, names,
                                        n ? program_built : NULL, n);
    free(devices);
    free(headers);
    free(names);
    R32(c, (uint32_t)error);
}

/* the program that the notice is about does not exist yet when the linking starts */
static void program_linked(cl_program program, void *user)
{
    struct notice *n = user;
    n->object = program ? handle_for_opaque(program) : 0;
    program_built(program, n);
}

BRIDGE(b_clLinkProgram)
{
    void **devices = objects_in(A(c, 2), A(c, 1)), **inputs = objects_in(A(c, 5), A(c, 4));
    struct notice *n = notice(A(c, 6), A(c, 7), 0);
    cl_int error = CL_SUCCESS;
    cl_program made = CL(clLinkProgram)(OBJECT(c, 0), A(c, 1), (cl_device_id *)devices, AS(c, 3), A(c, 4), (cl_program *)inputs,
                                        n ? program_linked : NULL, n, &error);
    give_error(A(c, 8), error);
    R32(c, made ? handle_for_opaque(made) : 0);
    free(devices);
    free(inputs);
}

BRIDGE(b_clCreateProgramWithBuiltInKernels)
{
    void **devices = objects_in(A(c, 2), A(c, 1));
    CREATED(c, 4, CL(clCreateProgramWithBuiltInKernels)(OBJECT(c, 0), A(c, 1), (cl_device_id *)devices, AS(c, 3), &error));
    free(devices);
}

BRIDGE(b_clUnloadPlatformCompiler) { R32(c, (uint32_t)CL(clUnloadPlatformCompiler)(OBJECT(c, 0))); }

BRIDGE(b_clUnloadCompiler)
{
    (void)c;
    cl_int (*unload)(void) = (cl_int (*)(void))symbol("clUnloadCompiler");
    R32(c, unload ? (uint32_t)unload() : 0);
}

BRIDGE(b_clCreateKernel) { CREATED(c, 2, CL(clCreateKernel)(OBJECT(c, 0), AS(c, 1), &error)); }

BRIDGE(b_clCreateKernelsInProgram)
{
    cl_uint count = 0, most = A(c, 1);
    cl_kernel *list = A(c, 2) && most ? calloc(most, sizeof(*list)) : NULL;
    cl_int error = CL(clCreateKernelsInProgram)(OBJECT(c, 0), most, list, &count);
    if (!error) objects_out(A(c, 2), (void **)list, list ? (count < most ? count : most) : 0);
    if (!error && A(c, 3)) gw32(A(c, 3), count);
    free(list);
    R32(c, (uint32_t)error);
}

BRIDGE(b_clSetKernelArg)
{
    __typeof__(&clSetKernelArg) set = CL(clSetKernelArg);
    cl_kernel kernel = OBJECT(c, 0);
    uint32_t size = A(c, 2), value = A(c, 3);
    /* memory objects and samplers are four bytes to the program and eight to the host */
    if (size == 4 && value) {
        void *o = object(gr32(value));
        if (o && set(kernel, A(c, 1), sizeof(o), &o) == CL_SUCCESS) {
            R32(c, 0);
            return;
        }
    }
    cl_int error = set(kernel, A(c, 1), size, gp(value));
    if (error == CL_INVALID_ARG_SIZE && size == 4 && value && !gr32(value)) {
        void *none = NULL;
        error = set(kernel, A(c, 1), sizeof(none), &none);
    }
    R32(c, (uint32_t)error);
}

/* commands */

BRIDGE(b_clEnqueueReadBuffer)
{
    struct waits w;
    waits_in(&w, c, 6);
    R32(c, waits_done(&w, CL(clEnqueueReadBuffer)(OBJECT(c, 0), OBJECT(c, 1), A(c, 2), A(c, 3), A(c, 4), gp(A(c, 5)), WAITS(&w))));
}

BRIDGE(b_clEnqueueWriteBuffer)
{
    struct waits w;
    waits_in(&w, c, 6);
    R32(c, waits_done(&w, CL(clEnqueueWriteBuffer)(OBJECT(c, 0), OBJECT(c, 1), A(c, 2), A(c, 3), A(c, 4), gp(A(c, 5)), WAITS(&w))));
}

BRIDGE(b_clEnqueueCopyBuffer)
{
    struct waits w;
    waits_in(&w, c, 6);
    R32(c, waits_done(&w, CL(clEnqueueCopyBuffer)(OBJECT(c, 0), OBJECT(c, 1), OBJECT(c, 2), A(c, 3), A(c, 4), A(c, 5), WAITS(&w))));
}

BRIDGE(b_clEnqueueFillBuffer)
{
    struct waits w;
    waits_in(&w, c, 6);
    /* without an event, OpenCL on Apple silicon fills the buffer with whatever is on its stack */
    cl_int error = CL(clEnqueueFillBuffer)(OBJECT(c, 0), OBJECT(c, 1), gp(A(c, 2)), A(c, 3), A(c, 4), A(c, 5), w.count, w.list, &w.made);
    if (!w.out && !error && w.made) CL(clReleaseEvent)(w.made);
    R32(c, waits_done(&w, error));
}

BRIDGE(b_clEnqueueFillImage)
{
    struct waits w;
    size_t origin[3], region[3];
    waits_in(&w, c, 5);
    R32(c, waits_done(&w, CL(clEnqueueFillImage)(OBJECT(c, 0), OBJECT(c, 1), gp(A(c, 2)), sizes_in(A(c, 3), 3, origin),
                                                 sizes_in(A(c, 4), 3, region), WAITS(&w))));
}

BRIDGE(b_clEnqueueMigrateMemObjects)
{
    struct waits w;
    waits_in(&w, c, 5);
    void **list = objects_in(A(c, 2), A(c, 1));
    R32(c, waits_done(&w, CL(clEnqueueMigrateMemObjects)(OBJECT(c, 0), A(c, 1), (cl_mem *)list, AQ(c, 3), WAITS(&w))));
    free(list);
}

BRIDGE(b_clEnqueueReadBufferRect)
{
    struct waits w;
    size_t origin[3], host[3], region[3];
    waits_in(&w, c, 11);
    R32(c, waits_done(&w, CL(clEnqueueReadBufferRect)(OBJECT(c, 0), OBJECT(c, 1), A(c, 2), sizes_in(A(c, 3), 3, origin), sizes_in(A(c, 4), 3, host),
                                                      sizes_in(A(c, 5), 3, region), A(c, 6), A(c, 7), A(c, 8), A(c, 9), gp(A(c, 10)), WAITS(&w))));
}

BRIDGE(b_clEnqueueWriteBufferRect)
{
    struct waits w;
    size_t origin[3], host[3], region[3];
    waits_in(&w, c, 11);
    R32(c, waits_done(&w, CL(clEnqueueWriteBufferRect)(OBJECT(c, 0), OBJECT(c, 1), A(c, 2), sizes_in(A(c, 3), 3, origin), sizes_in(A(c, 4), 3, host),
                                                       sizes_in(A(c, 5), 3, region), A(c, 6), A(c, 7), A(c, 8), A(c, 9), gp(A(c, 10)), WAITS(&w))));
}

BRIDGE(b_clEnqueueCopyBufferRect)
{
    struct waits w;
    size_t from[3], to[3], region[3];
    waits_in(&w, c, 10);
    R32(c, waits_done(&w, CL(clEnqueueCopyBufferRect)(OBJECT(c, 0), OBJECT(c, 1), OBJECT(c, 2), sizes_in(A(c, 3), 3, from), sizes_in(A(c, 4), 3, to),
                                                      sizes_in(A(c, 5), 3, region), A(c, 6), A(c, 7), A(c, 8), A(c, 9), WAITS(&w))));
}

BRIDGE(b_clEnqueueReadImage)
{
    struct waits w;
    size_t origin[3], region[3];
    waits_in(&w, c, 8);
    R32(c, waits_done(&w, CL(clEnqueueReadImage)(OBJECT(c, 0), OBJECT(c, 1), A(c, 2), sizes_in(A(c, 3), 3, origin),
                                                 sizes_in(A(c, 4), 3, region), A(c, 5), A(c, 6), gp(A(c, 7)), WAITS(&w))));
}

BRIDGE(b_clEnqueueWriteImage)
{
    struct waits w;
    size_t origin[3], region[3];
    waits_in(&w, c, 8);
    R32(c, waits_done(&w, CL(clEnqueueWriteImage)(OBJECT(c, 0), OBJECT(c, 1), A(c, 2), sizes_in(A(c, 3), 3, origin),
                                                  sizes_in(A(c, 4), 3, region), A(c, 5), A(c, 6), gp(A(c, 7)), WAITS(&w))));
}

BRIDGE(b_clEnqueueCopyImage)
{
    struct waits w;
    size_t from[3], to[3], region[3];
    waits_in(&w, c, 6);
    R32(c, waits_done(&w, CL(clEnqueueCopyImage)(OBJECT(c, 0), OBJECT(c, 1), OBJECT(c, 2), sizes_in(A(c, 3), 3, from),
                                                 sizes_in(A(c, 4), 3, to), sizes_in(A(c, 5), 3, region), WAITS(&w))));
}

BRIDGE(b_clEnqueueCopyImageToBuffer)
{
    struct waits w;
    size_t from[3], region[3];
    waits_in(&w, c, 6);
    R32(c, waits_done(&w, CL(clEnqueueCopyImageToBuffer)(OBJECT(c, 0), OBJECT(c, 1), OBJECT(c, 2), sizes_in(A(c, 3), 3, from),
                                                         sizes_in(A(c, 4), 3, region), A(c, 5), WAITS(&w))));
}

BRIDGE(b_clEnqueueCopyBufferToImage)
{
    struct waits w;
    size_t to[3], region[3];
    waits_in(&w, c, 6);
    R32(c, waits_done(&w, CL(clEnqueueCopyBufferToImage)(OBJECT(c, 0), OBJECT(c, 1), OBJECT(c, 2), A(c, 3), sizes_in(A(c, 4), 3, to),
                                                         sizes_in(A(c, 5), 3, region), WAITS(&w))));
}

/* memory that OpenCL maps outside the program's reach is shown through a copy */
struct mapping {
    uint32_t guest;
    char *host;
    size_t row, rows, slices, row_pitch, slice_pitch;
    int written;
    struct mapping *next;
};

static struct mapping *mappings;
static pthread_mutex_t mappings_lock = PTHREAD_MUTEX_INITIALIZER;

static void copy_mapping(const struct mapping *m, int to_guest)
{
    for (size_t z = 0; z < m->slices; ++z)
        for (size_t y = 0; y < m->rows; ++y) {
            size_t offset = z * m->slice_pitch + y * m->row_pitch;
            char *guest = (char *)g2h(m->guest) + offset, *host = m->host + offset;
            memcpy(to_guest ? guest : host, to_guest ? host : guest, m->row);
        }
}

static uint32_t show_mapping(struct mapping m, int discard)
{
    if (h_in_guest(m.host)) return h2g(m.host);
    size_t size = m.slices > 1 ? m.slices * m.slice_pitch : m.rows * m.row_pitch;
    struct mapping *kept = malloc(sizeof(*kept));
    m.guest = gmalloc((uint32_t)(size ? size : 1));
    if (!kept || !m.guest) {
        free(kept);
        return 0;
    }
    *kept = m;
    if (!discard) copy_mapping(kept, 1);
    pthread_mutex_lock(&mappings_lock);
    kept->next = mappings;
    mappings = kept;
    pthread_mutex_unlock(&mappings_lock);
    return m.guest;
}

BRIDGE(b_clEnqueueMapBuffer)
{
    struct waits w;
    cl_int error = CL_SUCCESS;
    size_t size = A(c, 6);
    waits_in(&w, c, 7);
    char *host = CL(clEnqueueMapBuffer)(OBJECT(c, 0), OBJECT(c, 1), CL_TRUE, AQ(c, 3), A(c, 5), size, WAITS(&w), &error);
    waits_done(&w, error);
    give_error(A(c, 10), error);
    struct mapping m = {.host = host, .row = size, .rows = 1, .slices = 1, .row_pitch = size, .written = (AQ(c, 3) & CL_MAP_WRITE) != 0};
    R32(c, error || !host ? 0 : show_mapping(m, 0));
}

BRIDGE(b_clEnqueueMapImage)
{
    struct waits w;
    cl_int error = CL_SUCCESS;
    size_t origin[3] = {0}, region[3] = {0}, row = 0, slice = 0, element = 0;
    cl_mem image = OBJECT(c, 1);
    waits_in(&w, c, 9);
    sizes_in(A(c, 6), 3, region);
    char *host = CL(clEnqueueMapImage)(OBJECT(c, 0), image, CL_TRUE, AQ(c, 3), sizes_in(A(c, 5), 3, origin), region, &row, &slice,
                                       WAITS(&w), &error);
    waits_done(&w, error);
    give_error(A(c, 12), error);
    if (!error && image) CL(clGetImageInfo)(image, CL_IMAGE_ELEMENT_SIZE, sizeof(element), &element, NULL);
    if (!error && A(c, 7)) gw32(A(c, 7), (uint32_t)row);
    if (!error && A(c, 8)) gw32(A(c, 8), (uint32_t)slice);
    struct mapping m = {.host = host, .row = region[0] * element, .rows = region[1], .slices = region[2], .row_pitch = row,
                        .slice_pitch = slice, .written = (AQ(c, 3) & CL_MAP_WRITE) != 0};
    R32(c, error || !host ? 0 : show_mapping(m, 0));
}

BRIDGE(b_clEnqueueUnmapMemObject)
{
    struct waits w;
    waits_in(&w, c, 3);
    void *host = gp(A(c, 2));
    pthread_mutex_lock(&mappings_lock);
    struct mapping **at = &mappings;
    while (*at && (*at)->guest != A(c, 2)) at = &(*at)->next;
    struct mapping *m = *at;
    if (m) *at = m->next;
    pthread_mutex_unlock(&mappings_lock);
    if (m) {
        if (w.list && m->written) CL(clWaitForEvents)(w.count, w.list);
        if (m->written) copy_mapping(m, 0);
        host = m->host;
        gfree(m->guest);
        free(m);
    }
    R32(c, waits_done(&w, CL(clEnqueueUnmapMemObject)(OBJECT(c, 0), OBJECT(c, 1), host, WAITS(&w))));
}

BRIDGE(b_clEnqueueNDRangeKernel)
{
    struct waits w;
    size_t offset[3], global[3], local[3];
    cl_uint dimensions = A(c, 2);
    waits_in(&w, c, 6);
    R32(c, waits_done(&w, CL(clEnqueueNDRangeKernel)(OBJECT(c, 0), OBJECT(c, 1), dimensions, sizes_in(A(c, 3), dimensions, offset),
                                                     sizes_in(A(c, 4), dimensions, global), sizes_in(A(c, 5), dimensions, local), WAITS(&w))));
}

BRIDGE(b_clEnqueueTask)
{
    struct waits w;
    waits_in(&w, c, 2);
    R32(c, waits_done(&w, CL(clEnqueueTask)(OBJECT(c, 0), OBJECT(c, 1), WAITS(&w))));
}

/* answer() says that no device runs native kernels */
BRIDGE(b_clEnqueueNativeKernel) { R32(c, (uint32_t)(OBJECT(c, 0) ? CL_INVALID_OPERATION : CL_INVALID_COMMAND_QUEUE)); }

BRIDGE(b_clEnqueueMarker)
{
    cl_event event = NULL;
    cl_int error = A(c, 1) ? CL(clEnqueueMarker)(OBJECT(c, 0), &event) : CL_INVALID_VALUE;
    if (!error) gw32(A(c, 1), handle_for_opaque(event));
    R32(c, (uint32_t)error);
}

BRIDGE(b_clEnqueueMarkerWithWaitList)
{
    struct waits w;
    waits_in(&w, c, 1);
    R32(c, waits_done(&w, CL(clEnqueueMarkerWithWaitList)(OBJECT(c, 0), WAITS(&w))));
}

BRIDGE(b_clEnqueueBarrierWithWaitList)
{
    struct waits w;
    waits_in(&w, c, 1);
    R32(c, waits_done(&w, CL(clEnqueueBarrierWithWaitList)(OBJECT(c, 0), WAITS(&w))));
}

BRIDGE(b_clEnqueueWaitForEvents)
{
    void **list = objects_in(A(c, 2), A(c, 1));
    R32(c, (uint32_t)CL(clEnqueueWaitForEvents)(OBJECT(c, 0), A(c, 1), (cl_event *)list));
    free(list);
}

BRIDGE(b_clEnqueueBarrier) { R32(c, (uint32_t)CL(clEnqueueBarrier)(OBJECT(c, 0))); }

BRIDGE(b_clWaitForEvents)
{
    void **list = objects_in(A(c, 1), A(c, 0));
    R32(c, (uint32_t)CL(clWaitForEvents)(A(c, 0), (cl_event *)list));
    free(list);
}

/* objects shared with OpenGL */

static int reachable(struct gcall *c, int slot)
{
    if (!s32_mgl_enabled) return 1;
    give_error(A(c, slot), CL_INVALID_GL_OBJECT);
    R32(c, 0);
    return 0;
}

BRIDGE(b_clCreateFromGLBuffer)
{
    if (reachable(c, 4)) CREATED(c, 4, CL(clCreateFromGLBuffer)(OBJECT(c, 0), AQ(c, 1), A(c, 3), &error));
}

BRIDGE(b_clCreateFromGLTexture2D)
{
    if (reachable(c, 6))
        CREATED(c, 6, CL(clCreateFromGLTexture2D)(OBJECT(c, 0), AQ(c, 1), A(c, 3), (GLint)A(c, 4), A(c, 5), &error));
}

BRIDGE(b_clCreateFromGLTexture)
{
    if (reachable(c, 6)) CREATED(c, 6, CL(clCreateFromGLTexture)(OBJECT(c, 0), AQ(c, 1), A(c, 3), (GLint)A(c, 4), A(c, 5), &error));
}

BRIDGE(b_clCreateFromGLTexture3D)
{
    if (reachable(c, 6))
        CREATED(c, 6, CL(clCreateFromGLTexture3D)(OBJECT(c, 0), AQ(c, 1), A(c, 3), (GLint)A(c, 4), A(c, 5), &error));
}

BRIDGE(b_clCreateFromGLRenderbuffer)
{
    if (reachable(c, 4)) CREATED(c, 4, CL(clCreateFromGLRenderbuffer)(OBJECT(c, 0), AQ(c, 1), A(c, 3), &error));
}

BRIDGE(b_clGetGLObjectInfo) { R32(c, (uint32_t)CL(clGetGLObjectInfo)(OBJECT(c, 0), gp(A(c, 1)), gp(A(c, 2)))); }

BRIDGE(b_clEnqueueAcquireGLObjects)
{
    struct waits w;
    waits_in(&w, c, 3);
    void **list = objects_in(A(c, 2), A(c, 1));
    R32(c, waits_done(&w, CL(clEnqueueAcquireGLObjects)(OBJECT(c, 0), A(c, 1), (cl_mem *)list, WAITS(&w))));
    free(list);
}

BRIDGE(b_clEnqueueReleaseGLObjects)
{
    struct waits w;
    waits_in(&w, c, 3);
    void **list = objects_in(A(c, 2), A(c, 1));
    R32(c, waits_done(&w, CL(clEnqueueReleaseGLObjects)(OBJECT(c, 0), A(c, 1), (cl_mem *)list, WAITS(&w))));
    free(list);
}

CGLContextObj s32_cgl_host_context(uint32_t guest);

BRIDGE(b_clGetGLContextInfoAPPLE)
{
    cl_context context = OBJECT(c, 0);
    void *gl = s32_mgl_enabled ? NULL : s32_cgl_host_context(A(c, 1));
    cl_uint param = A(c, 2);
    if (!gl) {
        R32(c, (uint32_t)BAD_SHARE_GROUP);
        return;
    }
    answer(c, param, 3, ^cl_int(size_t size, void *value, size_t *needed) {
        return CL(clGetGLContextInfoAPPLE)(context, gl, param, size, value, needed);
    });
}

BRIDGE(b_clLogMessagesToSystemLogAPPLE) { syslog(LOG_ERR, "%s", A(c, 0) ? AS(c, 0) : ""); }
BRIDGE(b_clLogMessagesToStdoutAPPLE) { printf("%s\n", A(c, 0) ? AS(c, 0) : ""); }
BRIDGE(b_clLogMessagesToStderrAPPLE) { fprintf(stderr, "%s\n", A(c, 0) ? AS(c, 0) : ""); }

static uint32_t extension(const char *wanted)
{
    static const char *const known[] = {"clSetMemObjectDestructorAPPLE", "clLogMessagesToSystemLogAPPLE", "clLogMessagesToStdoutAPPLE",
                                        "clLogMessagesToStderrAPPLE", "clGetGLContextInfoAPPLE"};
    char name[64];
    for (size_t k = 0; wanted && k < sizeof(known) / sizeof(known[0]); ++k)
        if (!strcmp(known[k], wanted)) {
            snprintf(name, sizeof(name), "_%s", known[k]);
            return bridge_lookup(name);
        }
    return 0;
}

BRIDGE(b_clGetExtensionFunctionAddress) { R32(c, extension(AS(c, 0))); }
BRIDGE(b_clGetExtensionFunctionAddressForPlatform) { R32(c, extension(AS(c, 1))); }

#define E(name) BFN("_" #name, b_##name)

static const struct bridge_def defs[] = {
    E(clBuildProgram), E(clCreateBuffer), E(clCreateCommandQueue), E(clCreateContext), E(clCreateContextFromType),
    E(clCreateFromGLBuffer), E(clCreateFromGLRenderbuffer), E(clCreateFromGLTexture), E(clCreateFromGLTexture2D), E(clCreateFromGLTexture3D),
    E(clCreateImage2D), E(clCreateImage3D), E(clCreateKernel), E(clCreateKernelsInProgram), E(clCreateProgramWithBinary),
    E(clCreateProgramWithSource), E(clCreateSampler), E(clEnqueueAcquireGLObjects), E(clEnqueueBarrier), E(clEnqueueCopyBuffer),
    E(clEnqueueCopyBufferToImage), E(clEnqueueCopyImage), E(clEnqueueCopyImageToBuffer), E(clEnqueueMapBuffer),
    E(clEnqueueMapImage), E(clEnqueueMarker), E(clEnqueueNDRangeKernel), E(clEnqueueNativeKernel), E(clEnqueueReadBuffer),
    E(clEnqueueReadImage), E(clEnqueueReleaseGLObjects), E(clEnqueueTask), E(clEnqueueUnmapMemObject), E(clEnqueueWaitForEvents),
    E(clEnqueueWriteBuffer), E(clEnqueueWriteImage), E(clFinish), E(clFlush), E(clGetCommandQueueInfo), E(clGetContextInfo),
    E(clGetDeviceIDs), E(clGetDeviceInfo), E(clGetEventInfo), E(clGetEventProfilingInfo), E(clGetExtensionFunctionAddress),
    E(clGetGLContextInfoAPPLE), E(clGetGLObjectInfo), E(clGetGLTextureInfo), E(clGetImageInfo), E(clGetKernelArgInfo),
    E(clGetKernelInfo),     E(clGetKernelWorkGroupInfo), E(clGetMemObjectInfo), E(clGetPlatformIDs), E(clGetPlatformInfo), E(clGetProgramBuildInfo),
    E(clGetProgramInfo), E(clGetSamplerInfo), E(clGetSupportedImageFormats), E(clLogMessagesToStderrAPPLE),
    E(clLogMessagesToStdoutAPPLE), E(clLogMessagesToSystemLogAPPLE), E(clReleaseCommandQueue), E(clReleaseContext), E(clReleaseEvent),
    E(clReleaseKernel), E(clReleaseMemObject), E(clReleaseProgram), E(clReleaseSampler), E(clRetainCommandQueue), E(clRetainContext),
    E(clRetainEvent), E(clRetainKernel), E(clRetainMemObject), E(clRetainProgram), E(clRetainSampler), E(clSetCommandQueueProperty),
    E(clSetEventCallback), E(clSetKernelArg), E(clSetMemObjectDestructorAPPLE), E(clUnloadCompiler), E(clWaitForEvents),
    /* OpenCL 1.1, in Mac OS X 10.7 */
    E(clCreateSubBuffer), E(clCreateUserEvent), E(clEnqueueCopyBufferRect), E(clEnqueueReadBufferRect), E(clEnqueueWriteBufferRect),
    E(clSetMemObjectDestructorCallback), E(clSetUserEventStatus),
    /* OpenCL 1.2, in OS X 10.9 */
    E(clCompileProgram), E(clCreateImage), E(clCreateProgramWithBuiltInKernels), E(clCreateSubDevices), E(clEnqueueBarrierWithWaitList),
    E(clEnqueueFillBuffer), E(clEnqueueFillImage), E(clEnqueueMarkerWithWaitList), E(clEnqueueMigrateMemObjects),
    E(clGetExtensionFunctionAddressForPlatform), E(clLinkProgram), E(clReleaseDevice), E(clRetainDevice), E(clUnloadPlatformCompiler),
};

void bridge_opencl_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
