// link: $OUT/plug_steamclient/steamclient.dylib
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* A program linked to Steam's library, which only DYLD_LIBRARY_PATH leads to */
extern void *CreateInterface(const char *version, int *status);
typedef bool (*get_fn)(void *, const char *, bool *);

int main(void)
{
    char dir[1024], folders[2100];
    if (!getcwd(dir, sizeof(dir))) return 1;
    snprintf(folders, sizeof(folders), "%s/nowhere:%s/steamclient", dir, dir);
    setenv("DYLD_LIBRARY_PATH", folders, 1);
    int status = -1;
    void *stats = CreateInterface("STEAMUSERSTATS_INTERFACE_VERSION011", &status);
    printf("linked %d, status %d\n", stats != NULL, status);
    if (!stats) return 1;
    bool has = false;
    printf("asked %d\n", ((get_fn)(*(void ***)stats)[6])(stats, "FIRST", &has));
    status = -1;
    printf("unknown %d", CreateInterface("Nothing001", &status) != NULL);
    printf(", status %d\n", status);
    return 0;
}
