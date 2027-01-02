// link: $OUT/bin/rank.dylib
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Garry's Mod names its libraries with @rpath, without a run path. */
int rank_twice(int value);

int main(void)
{
    printf("the program's: %d\n", rank_twice(4));
    const char *list = getenv("DYLD_LIBRARY_PATH");
    printf("named to dyld: %d\n", list && strstr(list, "/bin") != NULL);
    return 0;
}
