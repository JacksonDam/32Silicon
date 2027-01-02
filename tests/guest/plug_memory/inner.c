// program
/* started by dyld_start_in_memory out of memory */
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile int set_up, zeros[30000];
static const char *first_argument;
static volatile int numbers[20000] = {[9999] = 4, [19999] = 7};
static char *pointed = "through a pointer";

__attribute__((constructor)) static void prepare(int argc, char **argv) { set_up = argc; first_argument = argv[0]; }
static void at_exit(void) { printf("exit function\n"); }

int main(int argc, char **argv, char **envp)
{
    char **apple = envp;
    extern const struct mach_header _mh_execute_header;
    Dl_info info;
    int empty = 1;
    while (*apple++);
    for (int k = 0; k < 30000; ++k) empty &= !zeros[k];
    printf("arguments %d, set up with %d %d\n", argc, set_up, first_argument == argv[0]);
    printf("data %s, %d, zeros %d\n", pointed, numbers[9999] + numbers[19999], empty);
    printf("environment %d %d, executable_path %d\n", envp == argv + argc + 1, getenv("HOME") != NULL,
           apple[0] && (!strncmp(apple[0], "executable_path=", 16) || apple[0][0] == '/'));
    printf("first image %d at %#x, slide %ld\n", _dyld_get_image_header(0) == &_mh_execute_header,
           (unsigned)_dyld_get_image_header(0), (long)_dyld_get_image_vmaddr_slide(0));
    printf("dladdr %d, main program's symbol %d\n", dladdr((void *)main, &info) && info.dli_fbase == &_mh_execute_header,
           dlsym(RTLD_DEFAULT, "main") == (void *)main);
    atexit(at_exit);
    return 0;
}
