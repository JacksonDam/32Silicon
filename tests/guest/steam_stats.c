#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* With S32_STEAM_REMOTE_DIR a test run changes nothing in the player's account. An argument leaves it out. */
typedef void *(*create_fn)(const char *, int *);
typedef bool (*get_fn)(void *, const char *, bool *);
typedef bool (*set_fn)(void *, const char *);
typedef uint64_t (*upload_fn)(void *, uint64_t, int, int, const int *, int);

int main(int argc, char **argv)
{
    char dir[1024], path[1200];
    if (!getcwd(dir, sizeof(dir))) return 1;
    snprintf(path, sizeof(path), "%s/steamclient/steamclient.dylib", dir);
    if (argc < 2 && !getenv("S32_STEAM_REMOTE_DIR")) {
        setenv("S32_STEAM_REMOTE_DIR", "/nowhere", 1);
        execl(argv[0], argv[0], (char *)NULL);
        return 1;
    }
    void *library = dlopen(path, RTLD_NOW);
    create_fn create = library ? (create_fn)dlsym(library, "CreateInterface") : NULL;
    int status = -1;
    void *stats = create ? create("STEAMUSERSTATS_INTERFACE_VERSION011", &status) : NULL;
    if (!stats) return 1;
    void **vtable = *(void ***)stats;
    bool has = false;
    printf("asked %d", ((get_fn)vtable[6])(stats, "FIRST", &has));
    printf(", has it %d\n", has);
    printf("set %d\n", ((set_fn)vtable[7])(stats, "SECOND"));
    printf("score %llu\n", (unsigned long long)((upload_fn)vtable[31])(stats, 1, 1, 4000, NULL, 0));
    return 0;
}
