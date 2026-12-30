#include <dlfcn.h>
#include <libgen.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    char path[1024], folder[1024];
    const char *names[] = {"first", "second", "third"}, *functions[] = {"inner_value", "middle_value", "outer_value", "same_name", "strlen", "nothing"};
    strcpy(folder, dirname(argv[0]));
    for (int k = 2; k >= 0; --k) {
        snprintf(path, sizeof(path), "%s/plug_linked/%s.dylib", folder, names[k]);
        void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        printf("%s:", names[k]);
        for (int f = 0; f < 6; ++f) {
            int (*function)(const char *) = (int (*)(const char *))dlsym(handle, functions[f]);
            if (function) printf(" %s %d", functions[f], function("four"));
        }
        printf("\n");
    }
    return 0;
}
