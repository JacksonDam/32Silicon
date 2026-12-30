/* A game loads its game library anew for each level and each saved game. Every way to do that has to give a library that
   starts from its file, and to call what the old one left behind for its end. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[] = "/tmp/s32-game-XXXXXX", program[1200], *file;
static long file_size;
static CFURLRef url;
static CFBundleRef bundle;
static NSObjectFileImage object;
static NSModule module;
static void *handle;

typedef int (*function)(void);

static void put(const char *name, const void *bytes, size_t size)
{
    FILE *f = fopen(name, "wb");
    if (!f || fwrite(bytes, 1, size, f) != size) exit(1);
    fclose(f);
}

static int module_open(void) { return (module = NSLinkModule(object, "a level", NSLINKMODULE_OPTION_PRIVATE | NSLINKMODULE_OPTION_BINDNOW)) != NULL; }
static function module_find(const char *name)
{
    char symbol[64];
    snprintf(symbol, sizeof(symbol), "_%s", name);
    NSSymbol found = NSLookupSymbolInModule(module, symbol);
    return found ? (function)NSAddressOfSymbol(found) : NULL;
}

static int bundle_open(void) { return (bundle = CFBundleCreate(NULL, url)) && CFBundleLoadExecutable(bundle); }
static int bundle_open_quietly(void) { return (bundle = CFBundleCreate(NULL, url)) != NULL; }
static function bundle_find(const char *name)
{
    CFStringRef text = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
    function found = (function)CFBundleGetFunctionPointerForName(bundle, text);
    CFRelease(text);
    return found;
}
static void bundle_unload(void)
{
    CFBundleUnloadExecutable(bundle);
    printf("    still loaded %d\n", CFBundleIsExecutableLoaded(bundle));
}
static void bundle_unload_and_release(void)
{
    CFBundleUnloadExecutable(bundle);
    CFRelease(bundle);
}
static void bundle_release(void) { CFRelease(bundle); }

static int file_open(void)
{
    if (NSCreateObjectFileImageFromFile(program, &object) != NSObjectFileImageSuccess || !module_open()) return 0;
    return NSDestroyObjectFileImage(object);
}
static int memory_open(void)
{
    void *copy = NULL;
    vm_allocate(mach_task_self(), (vm_address_t *)&copy, (vm_size_t)file_size, VM_FLAGS_ANYWHERE);
    memcpy(copy, file, (size_t)file_size);
    return NSCreateObjectFileImageFromMemory(copy, (size_t)file_size, &object) == NSObjectFileImageSuccess && module_open();
}
static void module_close(void) { printf("    unlink %d\n", NSUnLinkModule(module, NSUNLINKMODULE_OPTION_NONE)); }
static void module_close_both(void)
{
    module_close();
    NSDestroyObjectFileImage(object);
}

static int dl_open(void) { return (handle = dlopen(program, RTLD_NOW)) != NULL; }
static function dl_find(const char *name) { return (function)dlsym(handle, name); }
static void dl_close(void) { printf("    close %d\n", dlclose(handle)); }

static const struct way {
    const char *name;
    int (*open)(void);
    function (*find)(const char *);
    void (*close)(void);
} ways[] = {
    {"dlopen", dl_open, dl_find, dl_close},
    {"CFBundle, unloaded", bundle_open, bundle_find, bundle_unload},
    {"CFBundle, unloaded and released", bundle_open, bundle_find, bundle_unload_and_release},
    {"CFBundle, only released", bundle_open_quietly, bundle_find, bundle_release},
    {"module from a file", file_open, module_find, module_close},
    {"module from memory", memory_open, module_find, module_close_both},
};

enum { BLOCKS = 400 };
static unsigned char *blocks[BLOCKS];
static unsigned sizes[BLOCKS], turn = 1;

static int damaged(void)
{
    int bad = 0;
    for (int k = 0; k < BLOCKS; ++k)
        for (unsigned n = 0; blocks[k] && n < sizes[k]; ++n) bad += blocks[k][n] != (unsigned char)(k + 1);
    return bad;
}

static void churn(void)
{
    for (int k = 0; k < BLOCKS; ++k) {
        turn = turn * 1103515245 + 12345;
        if (turn >> 16 & 1) continue;
        free(blocks[k]);
        sizes[k] = (turn >> 17) % ((turn >> 8 & 15) ? 3000 : 200000);
        blocks[k] = malloc(sizes[k]);
        memset(blocks[k], k + 1, sizes[k]);
    }
}

static void level(const struct way *way)
{
    if (!way->open()) {
        printf("    not loaded\n");
        return;
    }
    function init = way->find("level_init"), run = way->find("level_run"), stop = way->find("level_shutdown");
    if (!init || !run || !stop) {
        printf("    functions missing\n");
        return;
    }
    churn();
    printf("    init %d", init());
    churn();
    printf(" run %d\n", run());
    stop();
    way->close();
    churn();
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!getcwd(program, 1024) || !mkdtemp(root)) return 1;
    strcat(program, "/plug_game/level.dylib");
    FILE *f = fopen(program, "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    file_size = ftell(f);
    rewind(f);
    file = malloc((size_t)file_size);
    if (fread(file, 1, (size_t)file_size, f) != (size_t)file_size) return 1;
    fclose(f);
    ((struct mach_header *)file)->filetype = MH_BUNDLE;
    static const char info[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>CFBundleExecutable</key>"
                               "<string>Level</string><key>CFBundlePackageType</key><string>BNDL</string></dict></plist>\n";
    char path[1200], command[1300];
    for (unsigned k = 0; k < sizeof(ways) / sizeof(ways[0]); ++k) {
        snprintf(command, sizeof(command), "/bin/mkdir -p %s/%u.bundle/Contents/MacOS", root, k);
        system(command);
        snprintf(path, sizeof(path), "%s/%u.bundle/Contents/Info.plist", root, k);
        put(path, info, sizeof(info) - 1);
        snprintf(program, sizeof(program), "%s/%u.bundle/Contents/MacOS/Level", root, k);
        put(program, file, (size_t)file_size);
        snprintf(path, sizeof(path), "%s/%u.bundle", root, k);
        url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), true);
        printf("%s\n", ways[k].name);
        for (int n = 0; n < 3; ++n) level(&ways[k]);
        printf("  damaged %d heap %d\n", damaged(), malloc_zone_check(NULL));
    }
    snprintf(command, sizeof(command), "/bin/rm -r %s", root);
    system(command);
    printf("the end\n");
    return 0;
}
