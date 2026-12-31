// library: part.c
// link: -Wl,-U,_not_there
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern int part_value;
int part_add(int a, int b);
int part_calls(int (*function)(int));
const char *part_name(void);
extern __attribute__((weak_import)) int not_there(void);
int in_program = 12;
__attribute__((visibility("default"))) int program_function(int a) { return a * 3; }

__attribute__((constructor)) static void first(int argc, char **argv) { printf("constructor of the program, %d\n", argc); }
__attribute__((destructor)) static void last(void) { puts("destructor of the program"); }
static void at_exit(void) { puts("atexit"); }

int main(int argc, char **argv, char **envp, char **apple)
{
    printf("%d %d %d %s\n", part_value, part_add(2, 3), part_calls(program_function), part_name());
    printf("%d\n", not_there == NULL);
    atexit(at_exit);
    int (*add)(int, int) = dlsym(RTLD_DEFAULT, "part_add");
    printf("%d %d\n", add == part_add, add(4, 5));
    printf("%d\n", dlsym(RTLD_DEFAULT, "no_such_symbol") == NULL);
    printf("%d\n", strstr(dlerror(), "no_such_symbol") != NULL);
    double (*cosine)(double) = dlsym(RTLD_DEFAULT, "cos");
    printf("%g\n", cosine(0));
    int (*print)(const char *, ...) = dlsym(dlopen(NULL, RTLD_LAZY), "printf");
    print("%s %d %g\n", "printf by name", 5, 1.5);
    Dl_info info;
    printf("%d %s %s\n", dladdr(part_add, &info), info.dli_sname, strrchr(info.dli_fname, '/') + 1);
    printf("%d %s\n", dladdr(puts, &info), info.dli_sname);
    printf("%d\n", dlopen("/no/such/library.dylib", RTLD_NOW) == NULL);
    printf("%d\n", dlerror() != NULL);
    void *z = dlopen("/usr/lib/libz.1.dylib", RTLD_LAZY);
    unsigned long (*crc)(unsigned long, const char *, unsigned) = dlsym(z, "crc32");
    printf("%lx\n", crc(0, "hello", 5));
    void *part = dlopen("@rpath/libpart.dylib", RTLD_NOW);
    printf("%d %d\n", part != NULL, dlsym(part, "part_value") == &part_value);
    char path[1000];
    uint32_t size = sizeof(path);
    printf("%d %s\n", _NSGetExecutablePath(path, &size), strrchr(path, '/') + 1);
    printf("%d %s\n", _dyld_image_count() > 2, strrchr(_dyld_get_image_name(0), '/') + 1);
    const struct mach_header_64 *header = (void *)_dyld_get_image_header(0);
    unsigned long length;
    printf("%d %d\n", header->cputype == CPU_TYPE_X86_64, getsectiondata(header, "__TEXT", "__text", &length) != NULL);
    printf("%s %d %s\n", strrchr(argv[0], '/') + 1, envp[0] != NULL, getprogname());
    puts(getenv("HOME") ? "home" : "no home");
    return 0;
}
