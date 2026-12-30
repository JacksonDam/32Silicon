// sdk: 10.6
// framework: AGL
#include <AGL/agl.h>
#include <ApplicationServices/ApplicationServices.h>
#include <OpenGL/OpenGL.h>
#include <stdio.h>

/* Civilization IV counts every accelerated renderer and then uses only the ones at places 0, 2, 4 and so on */
int main(void)
{
    CGLRendererInfoObj info;
    GLint count = 0, all = 0, even = 0, first = 0, last = 0, value = 0;
    CGLQueryRendererInfo(CGDisplayIDToOpenGLDisplayMask(CGMainDisplayID()), &info, &count);
    for (GLint k = 0; k < count; ++k) {
        CGLDescribeRenderer(info, k, kCGLRPAccelerated, &value);
        if (value) ++all;
        if (value && !(k & 1)) ++even;
        if (!k) first = value;
        last = value;
    }
    printf("CGL: accelerated at even places as often as anywhere %d\n", all > 0 && all == even);
    printf("CGL: the first is accelerated %d, the last is not %d\n", first != 0, last == 0);
    printf("CGL: a place after the last one is refused %d\n", CGLDescribeRenderer(info, count, kCGLRPAccelerated, &value) != kCGLNoError);
    CGLDestroyRendererInfo(info);
    AGLRendererInfo agl = aglQueryRendererInfo(NULL, 0);
    value = 0;
    aglDescribeRenderer(agl, AGL_ACCELERATED, &value);
    printf("AGL: the first is accelerated %d\n", value != 0);
    aglDestroyRendererInfo(agl);
}
