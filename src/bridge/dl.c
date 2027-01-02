/* dlopen and its companions: the program's own i386 libraries, and names for the system's */
#include "bridge.h"
#include "gabi.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"
#include "old_libraries.h"
#include "../fork_locks.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { HANDLE_HOST = 0x40000000u, G_NEXT = 0xffffffffu, G_DEFAULT = 0xfffffffeu, G_SELF = 0xfffffffdu, G_MAIN_ONLY = 0xfffffffbu };

uint32_t s32_host_scalar_constant(const char *name);
uint32_t s32_guest_image_name(struct gimage *image);
struct gimage *s32_loaded_image(const char *path);

static _Thread_local char problem[1024];
static _Thread_local uint32_t problem_guest;
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

/* a library of this Mac, or of 10.6 only when host is NULL */
static struct {
    void *host;
    char *name;
} libraries[512];
static uint32_t library_count;

static int listed(const char *const *names, const char *name, size_t length)
{
    for (; *names; ++names)
        if (strlen(*names) == length && !strncmp(*names, name, length)) return 1;
    return 0;
}

/* "Frameworks/OpenGL.framework/OpenGL" gives OpenGL; a library inside a framework gives nothing */
static const char *framework_of(const char *path, size_t *length)
{
    const char *slash = strrchr(path, '/'), *leaf = slash ? slash + 1 : path;
    *length = strlen(leaf);
    const char *last = NULL;
    for (const char *p = path; (p = strstr(p, ".framework/")); ++p) last = p;
    if (!last || (size_t)(last - path) < *length || strncmp(last - *length, leaf, *length)) return NULL;
    const char *rest = last + 11;
    if (rest != leaf && (strncmp(rest, "Versions/", 9) || strchr(rest + 9, '/') + 1 != leaf)) return NULL;
    return leaf;
}

static uint32_t library_handle(void *host, const char *name)
{
    for (uint32_t k = 0; k < library_count; ++k)
        if (host ? libraries[k].host == host : !libraries[k].host && !strcmp(libraries[k].name, name)) return HANDLE_HOST + k;
    if (library_count == sizeof(libraries) / sizeof(libraries[0])) return 0;
    libraries[library_count].host = host;
    libraries[library_count].name = strdup(name);
    return HANDLE_HOST + library_count++;
}

static int linked(const char *path)
{
    for (struct gimage *image = loader_images; image; image = image->next)
        for (unsigned k = 0; k < image->ndeps; ++k)
            if (!strcmp(image->deps[k].name, path)) return 1;
    return 0;
}

/* The Mac's Java framework only asks the user to install Java, so it is never opened. */
int s32_is_java(const char *path)
{
    const char *inside = strstr(path, "/JavaVM.framework/"), *leaf = inside ? strrchr(path, '/') + 1 : NULL;
    static const char *const names[] = {"JavaVM", "libjvm.dylib", "libjvm_compat.dylib", "libclient.dylib", "libserver.dylib", NULL};
    return leaf && (listed(names, leaf, strlen(leaf)) || !strncmp(leaf, "libjvmlinkage", 13));
}

static uint32_t open_system(const char *path, int flags)
{
    if (!loader_is_system_path(path)) return 0;
    if (s32_is_java(path)) return flags & RTLD_NOLOAD && !linked(path) ? 0 : library_handle(NULL, "JavaVM");
    struct stat st;
    if (!stat(path, &st) && S_ISDIR(st.st_mode)) return 0;
    size_t length;
    const char *framework = framework_of(path, &length), *slash = strrchr(path, '/');
    char name[256];
    snprintf(name, sizeof(name), "%s", framework ? framework : slash + 1);
    void *host = dlopen(path, RTLD_LAZY | RTLD_GLOBAL | RTLD_NOLOAD);
    int known = framework ? listed(old_frameworks, framework, length) : listed(old_dylibs, slash + 1, strlen(slash + 1));
    if (flags & RTLD_NOLOAD) {
        for (uint32_t k = 0; k < library_count; ++k)
            if (host ? libraries[k].host == host : !strcmp(libraries[k].name, name)) return HANDLE_HOST + k;
        return linked(path) ? library_handle(host, name) : 0;
    }
    if (!host) {
        host = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
        if (host && s32_host) s32_host->frameworks_loaded();
    }
    if (!host && !known) return 0;
    return library_handle(host, name);
}

static const char *refusal(const char *path)
{
    static _Thread_local char text[128];
    struct stat st;
    if (stat(path, &st)) return NULL;
    if (!S_ISREG(st.st_mode)) return "not a file";
    if (st.st_size < 4096) return "file too short";
    uint8_t start[8] = {0};
    int fd = open(path, O_RDONLY);
    if (fd < 0) return "open() failed with errno=13";
    ssize_t got = read(fd, start, sizeof(start));
    close(fd);
    uint32_t magic;
    memcpy(&magic, start, 4);
    if (got == 8 && (magic == FAT_CIGAM || magic == FAT_MAGIC)) return "no matching architecture in universal wrapper";
    if (got == 8 && (magic == MH_MAGIC || magic == MH_CIGAM || magic == MH_MAGIC_64 || magic == MH_CIGAM_64)) return "mach-o, but wrong architecture";
    snprintf(text, sizeof(text), "unknown file type, first eight bytes: 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X 0x%02X", start[0], start[1],
             start[2], start[3], start[4], start[5], start[6], start[7]);
    return text;
}

/* a program at address 0 has no address to give */
static uint32_t handle_of(const struct gimage *image)
{
    return image->header ? image->header : 1;
}

uint32_t bridge_steam_import(const char *name, const char *library)
{
    const char *file = library ? strrchr(library, '/') : NULL;
    return file && !strcmp(file, "/steamclient.dylib") && *name == '_' ? s32_host_open()->steamclient_symbol(name + 1) : 0;
}

struct search {
    struct gimage *requester;
    int flags;
    int quiet;
    uint32_t handle;
    char refused[768];
};

static uint32_t steamclient_open(const char *path)
{
    const char *name = strrchr(path, '/');
    return name && !strcmp(name, "/steamclient.dylib") ? s32_host_open()->steamclient_open(path) : 0;
}

static int attempt(struct search *s, const char *path)
{
    int created = 0;
    struct gimage *image = NULL;
    if (s->flags & RTLD_NOLOAD) image = s32_loaded_image(path);
    else image = loader_dlopen(path, s->requester, &created);
    if (image) {
        ++image->opened;
        if (s->flags & RTLD_NODELETE) image->permanent = 1;
        if (created) {
            loader_run_initializers(image);
            bridge_notify_image_added(image);
        }
        s->handle = handle_of(image);
        return 1;
    }
    s->handle = s->flags & RTLD_NOLOAD ? 0 : steamclient_open(path);
    if (!s->handle) s->handle = open_system(path, s->flags);
    if (s->handle) return 1;
    const char *why = refusal(path);
    size_t used = strlen(s->refused);
    if (why) snprintf(s->refused + used, sizeof(s->refused) - used, "\n\t%s: %s", path, why);
    return 0;
}

static uint32_t open_library(const char *path, int flags, struct gimage *requester)
{
    struct search s = {.requester = requester, .flags = flags};
    if (*path && attempt(&s, path)) return s.handle;
    const char *home = getenv("HOME"), *slash = strrchr(path, '/'), *leaf = slash ? slash + 1 : path, *framework = NULL;
    char tried[PATH_MAX];
    for (const char *p = path; (p = strstr(p, ".framework/")); ++p) framework = p;
    if (framework) {
        while (framework > path && framework[-1] != '/') --framework;
        const char *const folders[] = {home, "/Library/Frameworks", "/Network/Library/Frameworks", "/System/Library/Frameworks"};
        for (int k = 0; k < 4; ++k) {
            snprintf(tried, sizeof(tried), "%s%s/%s", folders[k] ? folders[k] : "", k ? "" : "/Library/Frameworks", framework);
            if (strcmp(tried, path) && attempt(&s, tried)) return s.handle;
        }
    } else if (path[0] != '@') {
        const char *const folders[] = {home, "/usr/local/lib", "/lib", "/usr/lib"};
        for (int k = 0; k < 4; ++k) {
            snprintf(tried, sizeof(tried), "%s%s/%s", folders[k] ? folders[k] : "", k ? "" : "/lib", leaf);
            if (strcmp(tried, path) && attempt(&s, tried)) return s.handle;
        }
    }
    if (s.refused[0]) snprintf(problem, sizeof(problem), "dlopen(%s, %d): no suitable image found.  Did find:%s", path, flags, s.refused);
    else snprintf(problem, sizeof(problem), "dlopen(%s, %d): image not found", path, flags);
    return 0;
}

BRIDGE(b_dlopen)
{
    const char *path = AS(c, 0);
    int flags = (int)A(c, 1);
    problem[0] = '\0';
    loader_lock();
    struct gimage *requester = loader_image_at(c->ret);
    uint32_t handle = path ? open_library(path, flags, requester ? requester : loader_main) : loader_main ? handle_of(loader_main) : 1;
    if (!handle && flags & RTLD_NOLOAD) problem[0] = '\0';
    loader_unlock();
    R32(c, handle);
}

BRIDGE(b_dlopen_preflight)
{
    const char *path = AS(c, 0);
    problem[0] = '\0';
    size_t length;
    const char *framework = path ? framework_of(path, &length) : NULL, *slash = path ? strrchr(path, '/') : NULL;
    int found = path && loader_file_has_i386(path);
    if (!found && path && loader_is_system_path(path))
        found = s32_is_java(path) || dlopen_preflight(path) || (framework ? listed(old_frameworks, framework, length) : slash && listed(old_dylibs, slash + 1, strlen(slash + 1)));
    if (!found) snprintf(problem, sizeof(problem), "dlopen_preflight(%s): image not found", path ? path : "");
    R32(c, (uint32_t)found);
}

/* what the library would have found on its own: a function the Mac still has must come from it or from what it needs */
static int offers(uint32_t index, const char *name)
{
    void *host = libraries[index].host;
    if (!host || dlsym(host, name)) return 1;
    s32_host_open();
    return !dlsym(RTLD_DEFAULT, name);
}

static uint32_t system_symbol(const char *symbol, int constants)
{
    uint32_t address = loader_lookup_support(symbol);
    if (!address) address = bridge_lookup(symbol);
    if (!address && constants) address = s32_host_open()->recorded_constant(symbol);
    if (!address && constants) address = s32_host_open()->string_constant(symbol);
    if (!address && constants) address = s32_host_scalar_constant(symbol);
    return address;
}

BRIDGE(b_dlsym)
{
    uint32_t handle = A(c, 0), address = 0;
    const char *name = AS(c, 1) ? AS(c, 1) : "";
    char symbol[1024];
    snprintf(symbol, sizeof(symbol), "_%s", name);
    problem[0] = '\0';
    struct gimage *image = NULL, *caller = loader_image_at(c->ret);
    for (struct gimage *k = loader_images; k; k = k->next)
        if (handle_of(k) == handle) image = k;
    int known = 1;
    if (s32_host && s32_host->steamclient_handle(handle)) {
        address = s32_host->steamclient_symbol(name);
    } else if (image) {
        address = loader_lookup_with_linked(image, symbol);
        if (!address && image == loader_main) address = loader_lookup_global(symbol);
        if (!address) address = system_symbol(symbol, 0);
    } else if (handle >= HANDLE_HOST && handle < HANDLE_HOST + library_count) {
        if (offers(handle - HANDLE_HOST, name)) address = system_symbol(symbol, 1);
    } else if (handle == G_NEXT || handle == G_SELF) {
        for (struct gimage *k = caller && handle == G_NEXT ? caller->next : caller; k && !address; k = k->next) address = loader_lookup(k, symbol);
        if (!address) address = system_symbol(symbol, 1);
    } else if (handle == G_MAIN_ONLY) {
        address = loader_main ? loader_lookup(loader_main, symbol) : 0;
    } else if (handle == G_DEFAULT || !handle) {
        address = loader_lookup_global(symbol);
        if (!address) address = system_symbol(symbol, 1);
    } else {
        known = 0;
    }
    if (!address) bridge_not_found(symbol);
    if (!known) snprintf(problem, sizeof(problem), "invalid handle passed to dlsym()");
    else if (!address && handle >= G_MAIN_ONLY)
        snprintf(problem, sizeof(problem), "dlsym(%s, %s): symbol not found",
                 handle == G_NEXT ? "RTLD_NEXT" : handle == G_SELF ? "RTLD_SELF" : handle == G_MAIN_ONLY ? "RTLD_MAIN_ONLY" : "RTLD_DEFAULT", name);
    else if (!address) snprintf(problem, sizeof(problem), "dlsym(0x%x, %s): symbol not found", handle, name);
    R32(c, address);
}

BRIDGE(b_dlclose)
{
    uint32_t handle = A(c, 0);
    int result = (s32_host && s32_host->steamclient_handle(handle)) || (handle >= HANDLE_HOST && handle < HANDLE_HOST + library_count) ? 0 : -1;
    problem[0] = '\0';
    loader_lock();
    struct gimage *image = result ? loader_images : NULL;
    while (image && handle_of(image) != handle) image = image->next;
    if (image) result = loader_dlclose(image);
    loader_unlock();
    if (result) snprintf(problem, sizeof(problem), image ? "dlclose() called too many times" : "invalid handle passed to dlclose()");
    R32(c, (uint32_t)result);
}

BRIDGE(b_dlerror)
{
    if (!problem[0]) {
        R32(c, 0);
        return;
    }
    if (problem_guest) gfree(problem_guest);
    problem_guest = gstrdup(problem);
    problem[0] = '\0';
    R32(c, problem_guest);
}

static uint32_t kept_name(const char *text)
{
    static struct {
        char *text;
        uint32_t guest;
    } kept[256];
    static uint32_t count;
    s32_lock(&lock);
    uint32_t guest = 0;
    for (uint32_t k = 0; k < count && !guest; ++k)
        if (!strcmp(kept[k].text, text)) guest = kept[k].guest;
    if (!guest) {
        guest = gstrdup(text);
        if (count < 256) {
            kept[count].text = strdup(text);
            kept[count++].guest = guest;
        }
    }
    s32_unlock(&lock);
    return guest;
}

uint32_t s32_bridged_library_name(uint32_t address)
{
    if (address < STUB_BASE || !bridge_known((address - STUB_BASE) / STUB_SIZE)) return 0;
    const char *symbol = bridge_name((address - STUB_BASE) / STUB_SIZE);
    Dl_info host = {0};
    void *function = dlsym(RTLD_DEFAULT, symbol[0] == '_' ? symbol + 1 : symbol);
    if (!function || !dladdr(function, &host)) host.dli_fname = "/usr/lib/libSystem.B.dylib";
    return kept_name(host.dli_fname);
}

BRIDGE(b_dladdr)
{
    uint32_t address = A(c, 0), offset = 0, found = 1;
    struct gimage *image = loader_image_at(address);
    struct g_dl_info info = {0};
    if (image) {
        info.dli_fname = s32_guest_image_name(image);
        info.dli_fbase = image->header;
        const char *symbol = loader_symbol_for(address, &offset);
        if (symbol) {
            info.dli_sname = kept_name(symbol[0] == '_' ? symbol + 1 : symbol);
            info.dli_saddr = address - offset;
        }
    } else if (s32_host && s32_host->steamclient_dladdr(address, &info.dli_fname, &info.dli_fbase, &info.dli_sname, &info.dli_saddr)) {
        found = 1;
    } else if ((info.dli_fname = s32_bridged_library_name(address))) {
        const char *symbol = bridge_name((address - STUB_BASE) / STUB_SIZE);
        if (symbol[0] == '_') ++symbol;
        info.dli_fbase = STUB_BASE;
        info.dli_sname = kept_name(symbol);
        info.dli_saddr = STUB_BASE + (address - STUB_BASE) / STUB_SIZE * STUB_SIZE;
    } else {
        found = 0;
    }
    if (found && A(c, 1)) memcpy(AP(c, 1), &info, sizeof(info));
    R32(c, found);
}

static const struct bridge_def defs[] = {
    BFN("_dlopen", b_dlopen), BFN("_dlopen_preflight", b_dlopen_preflight), BFN("_dlsym", b_dlsym),
    BFN("_dlclose", b_dlclose), BFN("_dlerror", b_dlerror), BFN("_dladdr", b_dladdr),
};

void bridge_dl_register(void)
{
    s32_fork_lock(&lock, 1);
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
