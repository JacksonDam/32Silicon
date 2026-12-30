/* A game takes its library out of its data and writes the file anew for each level. In all, the libraries here are larger
   than the memory a 32-bit program can have. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { LEVELS = 45 };

static char root[] = "/tmp/s32-anew-XXXXXX", program[1200], *file;
static long file_size;
static int *mark;

typedef int (*function)(void);

static int put(const char *name)
{
    FILE *f = fopen(name, "wb");
    int good = f && fwrite(file, 1, (size_t)file_size, f) == (size_t)file_size;
    if (f) fclose(f);
    return good;
}

static int play(function next, function marked) { return next && marked && next() == 1 && next() == -1 && marked() == *mark; }

static int with_dlopen(void)
{
    void *handle = dlopen(program, RTLD_NOW);
    if (!handle) return 0;
    int good = play((function)dlsym(handle, "large_next"), (function)dlsym(handle, "large_mark"));
    return !dlclose(handle) && good;
}

static int with_bundle(void)
{
    char folder[1200];
    strcpy(folder, program);
    *strstr(folder, "/Contents") = '\0';
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)folder, (CFIndex)strlen(folder), true);
    CFBundleRef bundle = CFBundleCreate(NULL, url);
    CFRelease(url);
    if (!bundle) return 0;
    int good = CFBundleLoadExecutable(bundle) && play((function)CFBundleGetFunctionPointerForName(bundle, CFSTR("large_next")),
                                                      (function)CFBundleGetFunctionPointerForName(bundle, CFSTR("large_mark")));
    CFRelease(bundle);
    return good;
}

static void levels(const char *what, int (*way)(void), int other, int remove)
{
    int good = 0;
    for (int k = 0; k < LEVELS; ++k) {
        if (other) *mark = k + 1;
        if (remove) unlink(program);
        if (put(program) && way()) ++good;
    }
    printf("  %s: %d of %d\n", what, good, LEVELS);
}

static void all(const char *name, int (*way)(void))
{
    printf("%s\n", name);
    levels("the same over the old file", way, 0, 0);
    levels("the same in a new file", way, 0, 1);
    levels("another over the old file", way, 1, 0);
    levels("another in a new file", way, 1, 1);
}

int main(void)
{
    static const char info[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>CFBundleExecutable</key>"
                               "<string>Level</string><key>CFBundlePackageType</key><string>BNDL</string></dict></plist>\n";
    char command[1300], path[1200];
    setvbuf(stdout, NULL, _IONBF, 0);
    FILE *f = fopen("plug_game/large.dylib", "rb");
    if (!f || !mkdtemp(root)) return 1;
    fseek(f, 0, SEEK_END);
    file_size = ftell(f);
    rewind(f);
    file = malloc((size_t)file_size);
    if (fread(file, 1, (size_t)file_size, f) != (size_t)file_size) return 1;
    fclose(f);
    for (long k = 0; k + 16 <= file_size; k += 4)
        if (!memcmp(file + k, "EVELRAMLREHK", 12)) mark = (int *)(void *)(file + k + 12);
    if (!mark) return 1;

    snprintf(program, sizeof(program), "%s/level", root);
    all("dlopen", with_dlopen);
    int good = 0;
    for (int k = 0; k < LEVELS; ++k) {
        snprintf(program, sizeof(program), "%s/level%d", root, k);
        good += put(program) && with_dlopen();
        unlink(program);
    }
    printf("  a new name each time: %d of %d\n", good, LEVELS);

    snprintf(command, sizeof(command), "/bin/mkdir -p %s/A.bundle/Contents/MacOS", root);
    system(command);
    snprintf(path, sizeof(path), "%s/A.bundle/Contents/Info.plist", root);
    f = fopen(path, "wb");
    fwrite(info, 1, sizeof(info) - 1, f);
    fclose(f);
    snprintf(program, sizeof(program), "%s/A.bundle/Contents/MacOS/Level", root);
    ((struct mach_header *)(void *)file)->filetype = MH_BUNDLE;
    all("CFBundle", with_bundle);
    snprintf(command, sizeof(command), "/bin/rm -r %s", root);
    system(command);
    return 0;
}
