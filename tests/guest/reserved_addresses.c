// link: -image_base 0x80000000 -pagezero_name RESERVED -pagezero_prot 3
// A program that sets its lower 2 GB aside, and loads a library there once it has given a part back.
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <libgen.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

int main(int argc, char **argv)
{
    char path[1024], text[64] = "";
    munmap((void *)0x10000000, 0x10000000);
    snprintf(path, sizeof(path), "%s/plug_reserved/inner.dylib", dirname(argv[0]));
    void *library = dlopen(path, RTLD_NOW);
    CFStringRef (*inner)(void) = library ? (CFStringRef (*)(void))dlsym(library, "inner_text") : 0;
    if (!inner) {
        printf("%s\n", dlerror());
        return 1;
    }
    printf("inside the reservation: %d\n", (unsigned)inner >= 0x10000000 && (unsigned)inner < 0x20000000);
    Dl_info info;
    dladdr((void *)inner, &info);
    printf("%s in %s\n", info.dli_sname, strrchr(info.dli_fname, '/') + 1);
    CFStringGetCString(inner(), text, sizeof(text), kCFStringEncodingUTF8);
    printf("%s, %d characters\n", text, (int)CFStringGetLength(inner()));
    return 0;
}
