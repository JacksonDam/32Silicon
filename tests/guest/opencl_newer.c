// target: 10.9
// framework: OpenCL
// The functions of OpenCL 1.2: filling, waiting on lists, images from a description, compiling and linking in steps.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <OpenCL/opencl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile int told;
static cl_program told_program;
static char mark;

static void CL_CALLBACK notice(cl_program program, void *user)
{
    told_program = program;
    __sync_synchronize();
    told += user == &mark;
}

static int heard(int wanted)
{
    for (int k = 0; k < 2000 && told < wanted; ++k) usleep(1000);
    return told >= wanted;
}

int main(void)
{
    cl_platform_id platform;
    cl_device_id device;
    cl_uint n = 0;
    cl_int error = 0;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (clGetPlatformIDs(1, &platform, NULL) || clGetDeviceIDs(platform, CL_DEVICE_TYPE_ALL, 1, &device, &n)) return 1;
    printf("device %d %d\n", clRetainDevice(device), clReleaseDevice(device));
    cl_context context = clCreateContext(NULL, 1, &device, NULL, NULL, &error);
    cl_command_queue queue = clCreateCommandQueue(context, device, 0, &error);
    printf("queue %d\n", error);

    cl_mem buffer = clCreateBuffer(context, CL_MEM_READ_WRITE, 256, NULL, &error);
    cl_uint pattern = 0x01020304, back[64] = {0};
    cl_event filled = NULL, marked = NULL, fence = NULL, moved = NULL;
    printf("fill %d", clEnqueueFillBuffer(queue, buffer, &pattern, sizeof(pattern), 0, 256, 0, NULL, &filled));
    pattern = 7;
    printf(" part %d", clEnqueueFillBuffer(queue, buffer, &pattern, sizeof(pattern), 16, 32, 1, &filled, NULL));
    printf(" marker %d", clEnqueueMarkerWithWaitList(queue, 1, &filled, &marked));
    printf(" barrier %d", clEnqueueBarrierWithWaitList(queue, 1, &marked, &fence));
    printf(" both %d", clEnqueueMarkerWithWaitList(queue, 2, (cl_event[]){marked, fence}, NULL));
    printf(" none %d", clEnqueueMarkerWithWaitList(queue, 0, NULL, NULL));
    printf(" move %d\n", clEnqueueMigrateMemObjects(queue, 1, &buffer, CL_MIGRATE_MEM_OBJECT_HOST, 1, &fence, &moved));
    printf("events %d %d %d %d\n", filled != NULL, marked != NULL, fence != NULL, moved != NULL);
    clEnqueueReadBuffer(queue, buffer, CL_TRUE, 0, 256, back, 1, &moved, NULL);
    printf("%x %x %x %x %x\n", back[0], back[3], back[4], back[11], back[12]);
    printf("bad size %d\n", clEnqueueFillBuffer(queue, buffer, &pattern, 3, 0, 256, 0, NULL, NULL));

    cl_image_format format = {CL_RGBA, CL_UNORM_INT8};
    cl_uchar bytes[256], pixels[256] = {0};
    for (int k = 0; k < 256; ++k) bytes[k] = (cl_uchar)k;
    cl_image_desc shape = {.image_type = CL_MEM_OBJECT_IMAGE2D, .image_width = 4, .image_height = 8, .image_row_pitch = 32};
    cl_mem picture = clCreateImage(context, CL_MEM_READ_WRITE | CL_MEM_COPY_HOST_PTR, &format, &shape, bytes, &error);
    size_t width = 0, height = 0, zero[3] = {0}, all[3] = {4, 8, 1}, at[3] = {1, 2, 0}, two[3] = {2, 2, 1};
    clGetImageInfo(picture, CL_IMAGE_WIDTH, sizeof(width), &width, NULL);
    clGetImageInfo(picture, CL_IMAGE_HEIGHT, sizeof(height), &height, NULL);
    clEnqueueReadImage(queue, picture, CL_TRUE, zero, all, 0, 0, pixels, 0, NULL, NULL);
    printf("image %d %d x %d: %d %d %d\n", error, (int)width, (int)height, pixels[0], pixels[16], pixels[127]);
    cl_float colour[4] = {1, 0, 1, 0};
    printf("fill %d", clEnqueueFillImage(queue, picture, colour, at, two, 0, NULL, NULL));
    clEnqueueReadImage(queue, picture, CL_TRUE, zero, all, 0, 0, pixels, 0, NULL, NULL);
    printf(": %d %d %d %d %d %d\n", pixels[32], pixels[36], pixels[37], pixels[38], pixels[43], pixels[44]);
    shape = (cl_image_desc){.image_type = CL_MEM_OBJECT_IMAGE2D_ARRAY, .image_width = 4, .image_height = 4, .image_array_size = 3};
    cl_mem several = clCreateImage(context, CL_MEM_READ_ONLY, &format, &shape, NULL, &error);
    size_t count = 0;
    if (several) clGetImageInfo(several, CL_IMAGE_ARRAY_SIZE, sizeof(count), &count, NULL);
    printf("array %d %d\n", error, (int)count);
    shape.image_width = 0;
    cl_mem empty = clCreateImage(context, CL_MEM_READ_ONLY, &format, &shape, NULL, &error);
    printf("empty %d %d\n", empty != NULL, error);

    const char *header = "#define STEP 5\nint more(int v);\n", *library = "#include \"step.h\"\nint more(int v) { return v + STEP; }\n",
               *source = "#include \"step.h\"\n__kernel void count(__global int *v) { v[get_global_id(0)] = more((int)get_global_id(0)); }\n",
               *name = "step.h";
    cl_program step = clCreateProgramWithSource(context, 1, &header, NULL, &error), one = clCreateProgramWithSource(context, 1, &library, NULL, &error),
               other = clCreateProgramWithSource(context, 1, &source, NULL, &error);
    error = clCompileProgram(one, 1, &device, "", 1, &step, &name, NULL, NULL);
    if (error == CL_COMPILER_NOT_AVAILABLE) {
        printf("nothing compiles in steps here\n");
    } else {
        printf("compile %d", error);
        printf(" %d", clCompileProgram(other, 1, &device, NULL, 1, &step, &name, notice, &mark));
        int came = heard(1);
        printf(" told %d %d\n", came, told_program == other);
        cl_program whole = clLinkProgram(context, 1, &device, "", 2, (cl_program[]){one, other}, NULL, NULL, &error);
        printf("link %d %d\n", error, whole != NULL);
        cl_program again = clLinkProgram(context, 0, NULL, NULL, 2, (cl_program[]){one, other}, notice, &mark, &error);
        came = heard(2);
        printf("link %d told %d %d\n", error, came, told_program == again);
        cl_kernel kernel = clCreateKernel(whole, "count", &error);
        size_t items = 64;
        clSetKernelArg(kernel, 0, sizeof(buffer), &buffer);
        printf("run %d", clEnqueueNDRangeKernel(queue, kernel, 1, NULL, &items, NULL, 0, NULL, NULL));
        clEnqueueReadBuffer(queue, buffer, CL_TRUE, 0, 256, back, 0, NULL, NULL);
        printf(": %d %d %d\n", back[0], back[1], back[63]);
        clReleaseKernel(kernel);
        clReleaseProgram(whole);
    }
    cl_program none = clCreateProgramWithBuiltInKernels(context, 1, &device, "no such kernel", &error);
    printf("built in %d %d\n", none != NULL, error < 0);
    cl_device_partition_property parts[] = {CL_DEVICE_PARTITION_EQUALLY, 1 << 20, 0};
    n = 77;
    error = clCreateSubDevices(device, parts, 0, NULL, &n);
    printf("parts %d %d\n", error < 0, n);
    printf("unload %d\n", clUnloadPlatformCompiler(platform));
    printf("extensions %d %d\n", clGetExtensionFunctionAddressForPlatform(platform, "clNothingOfTheKind") == NULL,
           clGetExtensionFunctionAddressForPlatform(platform, "clLogMessagesToStdoutAPPLE") != NULL);
    clReleaseCommandQueue(queue);
    clReleaseContext(context);
    return 0;
}
