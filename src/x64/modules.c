#include "call.h"
#include "load.h"

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

/* The dynamic linker as programs used it before dlopen. A symbol is its address, a module of the program is its header. */

struct object_file {
    struct object_file *next;
    char *path;
    int temporary;
};

static struct object_file *object_files;
static pthread_mutex_t object_files_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t argument(const struct x64_cpu *c, unsigned n)
{
    static const uint8_t from[] = {X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9};
    return c->r[from[n]];
}

static int give(struct x64_cpu *c, uint64_t value)
{
    c->r[X_RAX] = value;
    return 0;
}

static struct x64_image *image_of(uint64_t header)
{
    for (struct x64_image *image = x64_images; image; image = image->next)
        if ((uint64_t)image->header == header) return image;
    return NULL;
}

static uint64_t symbol(const char *name)
{
    x64_loader_lock(1);
    uint64_t found = x64_symbol(name, NULL);
    x64_loader_lock(0);
    return found;
}

static uint64_t symbol_in(uint64_t header, const char *name)
{
    struct x64_image *image = image_of(header);
    Dl_info info;
    if (image) return x64_export_linked(image, name);
    if (!dladdr((void *)header, &info)) return 0;
    void *library = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
    uint64_t found = library ? x64_system_symbol(library, name) : 0;
    if (library) dlclose(library);
    return found;
}

static int do_defined(struct x64_cpu *c) { return give(c, symbol((const char *)argument(c, 0)) != 0); }
static int do_lookup(struct x64_cpu *c) { return give(c, symbol((const char *)argument(c, 0))); }
static int do_defined_in(struct x64_cpu *c) { return give(c, symbol_in(argument(c, 0), (const char *)argument(c, 1)) != 0); }
static int do_lookup_in(struct x64_cpu *c) { return give(c, symbol_in(argument(c, 0), (const char *)argument(c, 1))); }
static int do_address(struct x64_cpu *c) { return give(c, argument(c, 0)); }

static int do_module(struct x64_cpu *c)
{
    uint64_t address = argument(c, 0);
    struct x64_image *image = x64_image_at(address);
    Dl_info info;
    if (image) return give(c, (uint64_t)image->header);
    return give(c, address && dladdr((void *)address, &info) ? (uint64_t)info.dli_fbase : 0);
}

static int do_module_name(struct x64_cpu *c)
{
    struct x64_image *image = image_of(argument(c, 0));
    Dl_info info;
    if (image) return give(c, (uint64_t)image->path);
    return give(c, argument(c, 0) && dladdr((void *)argument(c, 0), &info) ? (uint64_t)info.dli_fname : 0);
}

static struct x64_image *add(const char *path, struct x64_image *from)
{
    void *system = NULL;
    x64_loader_lock(1);
    struct x64_image *image = x64_load(path, from, &system);
    if (image) {
        ++image->users;
        x64_initialise(image);
    }
    x64_loader_lock(0);
    return image;
}

static int do_add_image(struct x64_cpu *c)
{
    const char *path = (const char *)argument(c, 0);
    struct x64_image *image = add(path, x64_program);
    if (image) return give(c, (uint64_t)image->header);
    for (uint32_t n = dlopen(path, RTLD_LAZY) ? _dyld_image_count() : 0; n--;)
        if (!strcmp(_dyld_get_image_name(n), path)) return give(c, (uint64_t)_dyld_get_image_header(n));
    return give(c, 0);
}

static void remember(uint64_t to, const char *path, int temporary)
{
    struct object_file *file = malloc(sizeof(*file));
    *file = (struct object_file){NULL, strdup(path), temporary};
    pthread_mutex_lock(&object_files_lock);
    file->next = object_files;
    object_files = file;
    pthread_mutex_unlock(&object_files_lock);
    *(struct object_file **)to = file;
}

static int do_from_file(struct x64_cpu *c)
{
    const char *path = (const char *)argument(c, 0);
    if (access(path, R_OK)) return give(c, NSObjectFileImageAccess);
    if (!x64_has_code(path)) return give(c, NSObjectFileImageInappropriateFile);
    remember(argument(c, 1), path, 0);
    return give(c, NSObjectFileImageSuccess);
}

static int do_from_memory(struct x64_cpu *c)
{
    const uint8_t *from = (const uint8_t *)argument(c, 0);
    uint64_t size = argument(c, 1);
    const char *folder = getenv("TMPDIR");
    char path[1024];
    snprintf(path, sizeof(path), "%s/NSCreateObjectFileImageFromMemory-XXXXXX", folder ? folder : "/tmp");
    int file = mkstemp(path);
    if (file < 0) return give(c, NSObjectFileImageFailure);
    for (ssize_t n; size && (n = write(file, from, size)) > 0; from += n) size -= (uint64_t)n;
    close(file);
    if (size || !x64_has_code(path)) {
        unlink(path);
        return give(c, size ? NSObjectFileImageFailure : NSObjectFileImageFormat);
    }
    remember(argument(c, 2), path, 1);
    return give(c, NSObjectFileImageSuccess);
}

static int do_destroy(struct x64_cpu *c)
{
    int found = 0;
    pthread_mutex_lock(&object_files_lock);
    for (struct object_file **at = &object_files; *at; at = &(*at)->next) {
        struct object_file *file = *at;
        if ((uint64_t)file != argument(c, 0)) continue;
        *at = file->next;
        if (file->temporary) unlink(file->path);
        free(file->path);
        free(file);
        found = 1;
        break;
    }
    pthread_mutex_unlock(&object_files_lock);
    return give(c, (uint64_t)found);
}

static int do_link(struct x64_cpu *c)
{
    const struct object_file *file = (const struct object_file *)argument(c, 0);
    struct x64_image *image = add(file->path, x64_program);
    if (!image && !(argument(c, 2) & NSLINKMODULE_OPTION_RETURN_ON_ERROR)) {
        fprintf(stderr, "dyld: %s\n", x64_load_error);
        abort();
    }
    return give(c, image ? (uint64_t)image->header : 0);
}

static int do_unlink(struct x64_cpu *c) { return give(c, image_of(argument(c, 0)) != NULL); }

const struct x64_replacement x64_module_functions[] = {
    {"_NSIsSymbolNameDefined", do_defined},
    {"_NSIsSymbolNameDefinedWithHint", do_defined},
    {"_NSIsSymbolNameDefinedInImage", do_defined_in},
    {"_NSLookupAndBindSymbol", do_lookup},
    {"_NSLookupAndBindSymbolWithHint", do_lookup},
    {"_NSLookupSymbolInImage", do_lookup_in},
    {"_NSLookupSymbolInModule", do_lookup_in},
    {"_NSAddressOfSymbol", do_address},
    {"_NSModuleForSymbol", do_module},
    {"_NSNameOfModule", do_module_name},
    {"_NSLibraryNameForModule", do_module_name},
    {"_NSAddImage", do_add_image},
    {"_NSCreateObjectFileImageFromFile", do_from_file},
    {"_NSCreateObjectFileImageFromMemory", do_from_memory},
    {"_NSDestroyObjectFileImage", do_destroy},
    {"_NSLinkModule", do_link},
    {"_NSUnLinkModule", do_unlink},
    {NULL, NULL},
};
