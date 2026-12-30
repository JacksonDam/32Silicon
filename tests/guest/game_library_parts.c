/* what is shared between a program and a library that it loads and unloads, and libraries loaded more than once */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char root[] = "/tmp/s32-parts-XXXXXX", program[1200];
static char *file;
static long file_size;

typedef int (*function)(void);

static function find(NSModule module, const char *symbol)
{
    NSSymbol found = NSLookupSymbolInModule(module, symbol);
    return found ? (function)NSAddressOfSymbol(found) : NULL;
}

static int next(NSModule module)
{
    function call = find(module, "_parts_next");
    return call ? call() : -1;
}

static int listed(const char *name)
{
    int found = 0;
    for (uint32_t k = 0; k < _dyld_image_count(); ++k) {
        const char *at = _dyld_get_image_name(k);
        found += at && strstr(at, name) != NULL;
    }
    return found;
}

static void removed(const struct mach_header *header, intptr_t slide) { printf("  removed a bundle %d\n", header->filetype == MH_BUNDLE); }

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!getcwd(program, 1024) || !mkdtemp(root)) return 1;
    strcat(program, "/plug_game/parts.dylib");
    FILE *f = fopen(program, "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    file_size = ftell(f);
    rewind(f);
    file = malloc((size_t)file_size);
    if (fread(file, 1, (size_t)file_size, f) != (size_t)file_size) return 1;
    fclose(f);
    ((struct mach_header *)file)->filetype = MH_BUNDLE;
    snprintf(program, sizeof(program), "%s/Parts", root);
    f = fopen(program, "wb");
    if (!f || fwrite(file, 1, (size_t)file_size, f) != (size_t)file_size) return 1;
    fclose(f);
    _dyld_register_func_for_remove_image(removed);

    printf("one file, two modules\n");
    NSObjectFileImage object;
    if (NSCreateObjectFileImageFromFile(program, &object) != NSObjectFileImageSuccess) return 1;
    NSModule first = NSLinkModule(object, "one", NSLINKMODULE_OPTION_NONE), second = NSLinkModule(object, "two", NSLINKMODULE_OPTION_PRIVATE);
    printf("different %d\n", first && second && first != second);
    printf("first %d", next(first));
    printf(" %d", next(first));
    printf(" second %d\n", next(second));
    printf("listed %d by its name %d, module %d\n", listed("/Parts"), listed("two"), !strcmp(strrchr(NSNameOfModule(first), '/'), "/Parts"));
    printf("unlink %d\n", NSUnLinkModule(first, NSUNLINKMODULE_OPTION_NONE));
    printf("second %d listed %d\n", next(second), listed("/Parts"));
    first = NSLinkModule(object, "one", NSLINKMODULE_OPTION_NONE);
    printf("first %d", next(first));
    printf(" second %d\n", next(second));
    printf("unlink %d\n", NSUnLinkModule(first, NSUNLINKMODULE_OPTION_NONE));
    printf("unlink %d\n", NSUnLinkModule(second, NSUNLINKMODULE_OPTION_NONE));
    printf("listed %d destroy %d\n", listed("/Parts"), NSDestroyObjectFileImage(object));
    printf("nothing to unlink %d\n", NSUnLinkModule(NULL, NSUNLINKMODULE_OPTION_NONE));

    printf("from memory\n");
    char *copy = NULL;
    vm_allocate(mach_task_self(), (vm_address_t *)&copy, (vm_size_t)file_size, VM_FLAGS_ANYWHERE);
    memcpy(copy, file, (size_t)file_size);
    if (NSCreateObjectFileImageFromMemory(copy, (size_t)file_size, &object) != NSObjectFileImageSuccess) return 1;
    first = NSLinkModule(object, "a part", NSLINKMODULE_OPTION_DONT_CALL_MOD_INIT_ROUTINES);
    printf("not started %d", next(first));
    printf(" listed %d destroy %d\n", listed("a part"), NSDestroyObjectFileImage(object));
    printf("still there %d\n", next(first));
    const char *code = (const char *)find(first, "_parts_next");
    char before[8];
    memcpy(before, code, sizeof(before));
    printf("unlink %d\n", NSUnLinkModule(first, NSUNLINKMODULE_OPTION_KEEP_MEMORY_MAPPED));
    vm_allocate(mach_task_self(), (vm_address_t *)&copy, (vm_size_t)file_size, VM_FLAGS_ANYWHERE);
    memcpy(copy, file, (size_t)file_size);
    if (NSCreateObjectFileImageFromMemory(copy, (size_t)file_size, &object) != NSObjectFileImageSuccess) return 1;
    first = NSLinkModule(object, "a part", NSLINKMODULE_OPTION_NONE);
    printf("its memory is kept %d, the next one is elsewhere %d\n", !memcmp(before, code, sizeof(before)), (const char *)find(first, "_parts_next") != code);
    printf("unlink %d\n", NSUnLinkModule(first, NSUNLINKMODULE_OPTION_NONE));
    printf("destroy %d\n", NSDestroyObjectFileImage(object));

    printf("memory of both\n");
    void *handle = dlopen(program, RTLD_NOW);
    char *given = ((char *(*)(void))dlsym(handle, "parts_give"))();
    ((int (*)(char *))dlsym(handle, "parts_keep"))(strcpy(malloc(700), "the program's block"));
    ((function)dlsym(handle, "parts_at_exit"))();
    int same = ((function)dlsym(handle, "parts_key"))();
    printf("next %d key %d\n", ((function)dlsym(handle, "parts_next"))(), same);
    printf("close %d\n", dlclose(handle));
    printf("%s, %d bytes at least\n", given, malloc_size(given) >= 5000 ? 5000 : 0);
    free(given);
    handle = dlopen(program, RTLD_NOW);
    printf("next %d\n", ((function)dlsym(handle, "parts_next"))());

    printf("two owners\n");
    void *again = dlopen(program, RTLD_NOW);
    printf("same %d", again == handle);
    printf(" next %d\n", ((function)dlsym(again, "parts_next"))());
    printf("close %d", dlclose(handle));
    printf(" next %d\n", ((function)dlsym(again, "parts_next"))());
    printf("close %d\n", dlclose(again));
    printf("listed %d heap %d\n", listed("/Parts"), malloc_zone_check(NULL));
    unlink(program);
    rmdir(root);
    return 0;
}
