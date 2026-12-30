/* A bundle and a library that need another one, which is damaged: they are refused each time, and load once it is whole. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char root[] = "/tmp/s32-broken-XXXXXX", folder[1100];

typedef int (*function)(void);

static char *get(const char *name, long *size)
{
    FILE *f = fopen(name, "rb");
    if (!f) exit(1);
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    rewind(f);
    char *bytes = malloc((size_t)*size);
    if (fread(bytes, 1, (size_t)*size, f) != (size_t)*size) exit(1);
    fclose(f);
    return bytes;
}

static void put(const char *name, const void *bytes, size_t size)
{
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    unlink(path);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(bytes, 1, size, f) != size) exit(1);
    fclose(f);
}

static int listed(void)
{
    int found = 0;
    for (uint32_t k = 0; k < _dyld_image_count(); ++k) {
        const char *at = _dyld_get_image_name(k);
        found += at && strstr(at, root + 5) != NULL;
    }
    return found;
}

static void bundle_load(CFBundleRef bundle)
{
    printf("load %d", CFBundleLoadExecutable(bundle));
    printf(" loaded %d", CFBundleIsExecutableLoaded(bundle));
    function call = (function)CFBundleGetFunctionPointerForName(bundle, CFSTR("top_call"));
    printf(" function %d", call != NULL);
    if (call) printf(" call %d", call());
    printf(" listed %d\n", listed());
}

static void *library_load(const char *name)
{
    char path[1200];
    snprintf(path, sizeof(path), "%s/%s", folder, name);
    void *handle = dlopen(path, RTLD_NOW);
    printf("dlopen %d", handle != NULL);
    function call = handle ? (function)dlsym(handle, "top_call") : NULL;
    if (call) printf(" call %d", call());
    printf(" listed %d\n", listed());
    return handle;
}

int main(void)
{
    static const char info[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>CFBundleExecutable</key>"
                               "<string>A</string><key>CFBundlePackageType</key><string>BNDL</string></dict></plist>\n";
    long top_size, base_size;
    char command[1300];
    setvbuf(stdout, NULL, _IONBF, 0);
    char *top = get("plug_unload/top.dylib", &top_size), *base = get("plug_unload/base.dylib", &base_size);
    if (!mkdtemp(root)) return 1;
    snprintf(folder, sizeof(folder), "%s/A.bundle/Contents/MacOS", root);
    snprintf(command, sizeof(command), "/bin/mkdir -p %s", folder);
    system(command);
    put("../Info.plist", info, sizeof(info) - 1);
    put("lib.dylib", top, (size_t)top_size);
    put("A", top, (size_t)top_size);
    put("base.dylib", base, 600);

    char path[1200];
    snprintf(path, sizeof(path), "%s/A.bundle", root);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), true);
    CFBundleRef bundle = CFBundleCreate(NULL, url);
    bundle_load(bundle);
    bundle_load(bundle);
    library_load("lib.dylib");
    library_load("lib.dylib");

    put("base.dylib", base, (size_t)base_size);
    void *handle = library_load("lib.dylib");
    bundle_load(bundle);
    printf("close %d\n", handle ? dlclose(handle) : -1);
    snprintf(command, sizeof(command), "/bin/rm -r %s", root);
    system(command);
    return 0;
}
