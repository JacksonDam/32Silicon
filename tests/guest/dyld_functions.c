// sdk: 10.6
// link: --format classic -image_base 0x8ff00000 $SDK/usr/lib/crt1.10.5.o
/* Every name that dyld of Mac OS X 10.4 to 10.7 knew, asked for through Apple's start file, and what the functions do that
   only dyld had. */
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern int _dyld_func_lookup(const char *name, void **address);

static const char names[] =
    "_NSGetExecutablePath all_twolevel_modules_prebound bind_fully_image_containing_address bind_objc_module "
    "call_module_initializers_for_dylib dladdr dlclose dlerror dlopen dlopen_preflight dlsym "
    "dyld_register_image_state_change_handler find_unwind_sections fork_child fork_child_final fork_parent fork_prepare "
    "get_all_image_infos get_image_header get_image_header_containing_address get_image_name get_image_slide "
    "get_image_vmaddr_slide image_containing_address image_count image_path_containing_address install_handlers "
    "install_link_edit_symbol_handlers launched_prebound link_edit_error link_module lookup_and_bind lookup_and_bind_fully "
    "lookup_and_bind_with_hint make_delayed_module_initializer_calls mod_term_funcs moninit NSAddImage NSAddLibrary "
    "NSAddLibraryWithSearching NSAddressOfSymbol NSCreateObjectFileImageFromFile NSCreateObjectFileImageFromMemory "
    "NSDestroyObjectFileImage NSFindSectionAndOffsetInObjectFileImage NSGetSectionDataInObjectFileImage "
    "NSHasModInitObjectFileImage NSIsSymbolDefinedInObjectFileImage NSIsSymbolNameDefined NSIsSymbolNameDefinedInImage "
    "NSIsSymbolNameDefinedWithHint NSLibraryNameForModule NSLinkModule NSLookupAndBindSymbol NSLookupAndBindSymbolWithHint "
    "NSLookupSymbolInImage NSLookupSymbolInModule NSMakePrivateModulePublic NSModuleForSymbol NSNameOfModule NSNameOfSymbol "
    "NSSymbolDefinitionCountInObjectFileImage NSSymbolDefinitionNameInObjectFileImage NSSymbolReferenceCountInObjectFileImage "
    "NSSymbolReferenceNameInObjectFileImage register_binding_handler register_func_for_add_image "
    "register_func_for_remove_image register_thread_helpers shared_cache_some_image_overridden unlink_module update_prebinding "
    /* some of these were there, but only to say that they are missing */
    "fork_mach_init get_objc_module_sect_for_module lookup_and_bind_objc NSCreateCoreFileImageFromFile "
    "register_func_for_link_module no_such_function getpid";

static void *get(const char *name)
{
    char full[100];
    void *function = NULL;
    snprintf(full, sizeof(full), "__dyld_%s", name);
    int found = _dyld_func_lookup(full, &function);
    if (found != (function != NULL)) printf("%s: found %d, address %d\n", name, found, function != NULL);
    return function;
}

int main(void);
static int ranges, with_main;
static void range(char *low, char *high)
{
    ++ranges;
    with_main += low <= (char *)main && (char *)main < high;
}

static uint32_t told[3];
struct image_info { const struct mach_header *header; const char *path; uintptr_t date; };
static const char *state(int state, uint32_t count, const struct image_info *info)
{
    told[0] = (uint32_t)state;
    ++told[1];
    told[2] += count;
    if (!info[0].header || !info[0].path) printf("an image without a header or name\n");
    return NULL;
}

static char *bundle(unsigned long *size)
{
    FILE *f = fopen("plug_unload/base.dylib", "rb");
    if (!f) exit(1);
    fseek(f, 0, SEEK_END);
    *size = (unsigned long)ftell(f);
    rewind(f);
    char *bytes = malloc(*size);
    if (fread(bytes, 1, *size, f) != *size) exit(1);
    fclose(f);
    ((struct mach_header *)bytes)->filetype = MH_BUNDLE;
    return bytes;
}

int main(void)
{
    const struct mach_header *dyld = (const struct mach_header *)0x8fe00000;
    const struct segment_command *text = (const struct segment_command *)(dyld + 1);
    char *list = strdup(names), *rest = list, *name;
    int known = 0;
    while ((name = strsep(&rest, " "))) {
        const uint32_t function = (uint32_t)get(name);
        known += function != 0;
        if (!function) printf("no %s\n", name);
        else if (function < text->vmaddr + 0x1000 || function >= text->vmaddr + text->vmsize) printf("%s is not in dyld\n", name);
    }
    printf("known %d\n", known);

    uint32_t count = ((uint32_t (*)(void))get("image_count"))();
    const uint32_t *infos = ((const uint32_t *(*)(void))get("get_all_image_infos"))();
    printf("images %d %d\n", count == _dyld_image_count() && count, infos[0] >= 1 && infos[1] == count);
    const struct mach_header *header = ((const struct mach_header *(*)(uint32_t))get("get_image_header"))(0);
    printf("slide %ld of %#x\n", ((long (*)(const void *))get("get_image_slide"))(header), (unsigned)header);
    const char *path = ((const char *(*)(const void *))get("image_path_containing_address"))((void *)main);
    printf("path %d %d\n", path && !strcmp(path, _dyld_get_image_name(0)),
           ((const char *(*)(const void *))get("image_path_containing_address"))((void *)16) == NULL);
    ((void (*)(void (*)(char *, char *)))get("moninit"))(range);
    printf("code of images %d, main's %d\n", ranges > 0, with_main);

    void (*watch)(int, bool, const char *(*)(int, uint32_t, const struct image_info *)) = get("dyld_register_image_state_change_handler");
    watch(40, true, state);
    printf("state %u, calls %u, all %d\n", told[0], told[1], told[2] == count);
    memset(told, 0, sizeof(told));
    ((void (*)(void))get("fork_prepare"))();
    ((void (*)(void))get("fork_parent"))();
    ((void (*)(void))get("fork_child"))();
    ((void (*)(void))get("fork_child_final"))();
    printf("prebound %d %d\n", ((bool (*)(void))get("launched_prebound"))(), ((bool (*)(void))get("all_twolevel_modules_prebound"))());

    unsigned long size, offset = 0;
    char *bytes = bundle(&size);
    NSObjectFileImage file;
    if (((int (*)(const void *, unsigned long, NSObjectFileImage *))get("NSCreateObjectFileImageFromMemory"))(bytes, size, &file) != 1) return 1;
    const char *segment = NULL, *section = NULL;
    bool (*find)(NSObjectFileImage, unsigned long, const char **, const char **, unsigned long *) = get("NSFindSectionAndOffsetInObjectFileImage");
    bool found = find(file, ((const struct section *)((struct segment_command *)((struct mach_header *)bytes + 1) + 1))->addr + 3, &segment, &section, &offset);
    printf("section %d %s %s %lu, in the header %d\n", found, segment, section, offset, find(file, 0, NULL, NULL, NULL));
    printf("initializers %d\n", ((bool (*)(NSObjectFileImage))get("NSHasModInitObjectFileImage"))(file));
    NSModule module = ((NSModule (*)(const void *, unsigned long, const char *, uint32_t))get("link_module"))(bytes, size, "a bundle", 0);
    printf("linked %d, private %d, told of %u image\n", module != NULL, ((bool (*)(NSModule))get("NSMakePrivateModulePublic"))(module), told[2]);
    NSSymbol symbol = ((NSSymbol (*)(NSModule, const char *))get("NSLookupSymbolInModule"))(module, "_base_next");
    printf("call %d\n", ((int (*)(void))NSAddressOfSymbol(symbol))());
    printf("unlinked %d\n", ((bool (*)(NSModule, uint32_t))get("unlink_module"))(module, 0));
    return 0;
}
