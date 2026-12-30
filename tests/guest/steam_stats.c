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
typedef uint64_t (*attach_fn)(void *, uint64_t, uint64_t);
typedef uint64_t (*find_fn)(void *, const char *, int, int);
typedef bool (*set_user_stat_fn)(void *, uint64_t, const char *, int);
typedef bool (*set_user_fn)(void *, uint64_t, const char *);
typedef uint64_t (*store_user_fn)(void *, uint64_t);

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
    printf("attached %llu\n", (unsigned long long)((attach_fn)vtable[32])(stats, 1, 99));
    fflush(stdout);
    printf("board %llu\n", (unsigned long long)((find_fn)vtable[22])(stats, "NEW", 1, 1));
    void *players = create("SteamGameServerStats001", &status);
    if (!players) return 1;
    vtable = *(void ***)players;
    printf("a player's statistic %d", ((set_user_stat_fn)vtable[4])(players, 1, "KILLS", 3));
    printf(", achievement %d", ((set_user_fn)vtable[7])(players, 1, "THIRD"));
    printf(", stored %llu\n", (unsigned long long)((store_user_fn)vtable[9])(players, 1));
    return 0;
}
