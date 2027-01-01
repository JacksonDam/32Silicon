// link: $OUT/bin/tier.dylib
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Left 4 Dead: the libraries of the program are not beside it but in "bin", and others elsewhere need them too. */
int tier_twice(int value);

int main(void)
{
    printf("the program's: %d\n", tier_twice(4));
    void *match = dlopen("@loader_path/plug_game/match.dylib", RTLD_NOW);
    int (*value)(void) = match ? (int (*)(void))dlsym(match, "match_value") : NULL;
    printf("another library's: %d\n", value ? value() : -1);
    const char *list = getenv("DYLD_LIBRARY_PATH");
    printf("named to dyld: %d\n", list && strstr(list, "/bin") != NULL);
    return 0;
}
