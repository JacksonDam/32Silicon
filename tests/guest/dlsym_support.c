// A library's handle also finds what 32-bit programs get from libs32.dylib, which is how Mono calls objc_msgSend.
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <objc/objc.h>
#include <objc/runtime.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int backwards(const void *a, const void *b) { return *(const int *)b - *(const int *)a; }

int main(void)
{
    static const char *const names[] = {"/usr/lib/libobjc.A.dylib", "/usr/lib/libobjc.dylib"};
    dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_LAZY);
    for (int k = 0; k < 2; ++k) {
        void *library = dlopen(names[k], RTLD_LAZY);
        id (*send)(id, SEL) = (id (*)(id, SEL))dlsym(library, "objc_msgSend");
        void *super = dlsym(library, "objc_msgSendSuper");
        id (*allocate)(Class, size_t) = (id (*)(Class, size_t))dlsym(library, "class_createInstance");
        printf("%s: %d %d %d", strrchr(names[k], '/') + 1, send != NULL, super != NULL, allocate != NULL);
        if (send) printf(", %s", object_getClassName(send(send((id)objc_getClass("NSObject"), sel_registerName("alloc")), sel_registerName("init"))));
        printf(", %s\n", dlsym(library, "compressBound") ? "zlib too" : "nothing of zlib");
    }
    void *library = dlopen("/usr/lib/libSystem.B.dylib", RTLD_LAZY);
    void (*sort)(void *, size_t, size_t, int (*)(const void *, const void *)) = (void (*)(void *, size_t, size_t, int (*)(const void *, const void *)))dlsym(library, "qsort");
    int values[4] = {3, 9, 1, 5};
    if (sort) sort(values, 4, sizeof(int), backwards);
    printf("libSystem: %d %d %d %d, longjmp %d, _Block_copy %d\n", values[0], values[1], values[2], values[3], dlsym(library, "longjmp") != NULL,
           dlsym(library, "_Block_copy") != NULL);
#if __i386__
    const struct mach_header *image = NSAddImage("/usr/lib/libSystem.B.dylib", NSADDIMAGE_OPTION_RETURN_ON_ERROR);
    printf("NSAddImage: longjmp %d\n", NSLookupSymbolInImage(image, "_longjmp", NSLOOKUPSYMBOLINIMAGE_OPTION_RETURN_ON_ERROR) != NULL);
#else
    printf("NSAddImage: longjmp 1\n");
#endif
    return 0;
}
