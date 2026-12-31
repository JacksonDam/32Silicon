#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <dlfcn.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A loaded library is found again by every name that leads to its file, also by the one that dyld gives for it. */
static char folder[PATH_MAX];

static void ask(const char *how, const char *path, void *handle)
{
    void *found = dlopen(path, RTLD_LAZY | RTLD_NOLOAD);
    const struct mach_header *header = NSAddImage(path, NSADDIMAGE_OPTION_RETURN_ONLY_IF_LOADED | NSADDIMAGE_OPTION_RETURN_ON_ERROR);
    printf("%s: dlopen %s, NSAddImage %s\n", how, found ? found == handle ? "the library" : "another" : "nothing",
           header ? header->filetype == MH_DYLIB ? "the library" : "another" : "nothing");
    if (found) dlclose(found);
}

static const char *name_of(void *handle, const char *function)
{
    Dl_info info = {0};
    return handle && dladdr(dlsym(handle, function), &info) ? info.dli_fname : "none";
}

int main(void)
{
    char real[PATH_MAX], link[PATH_MAX], path[PATH_MAX], copy[PATH_MAX], bytes[4096];
    if (!getcwd(folder, sizeof(folder))) return 1;
    snprintf(real, sizeof(real), "%s/plug_unload", folder);
    snprintf(link, sizeof(link), "%s/loaded by link", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    unlink(link);
    if (symlink(real, link)) return 1;

    snprintf(path, sizeof(path), "%s/base.dylib", real);
    void *base = dlopen(path, RTLD_NOW);
    ask("its path", path, base);
    ask("dladdr's name", name_of(base, "base_next"), base);
    ask("a relative path", "plug_unload/base.dylib", base);
    snprintf(path, sizeof(path), "%s/base.dylib", link);
    ask("a link", path, base);

    snprintf(copy, sizeof(copy), "%s copy.dylib", link);
    FILE *from = fopen(path, "r"), *to = fopen(copy, "w");
    for (size_t n; from && to && (n = fread(bytes, 1, sizeof(bytes), from)) > 0;) fwrite(bytes, 1, n, to);
    fclose(from);
    fclose(to);
    ask("a copy that is not loaded", copy, base);
    ask("no such file", "/no/such/file.dylib", base);

    /* what an exported app's libraries are called */
    setenv("S32_GUEST_FOLDER", real, 1);
    setenv("S32_SHOWN_FOLDER", link, 1);
    snprintf(path, sizeof(path), "%s/holder.dylib", real);
    void *holder = dlopen(path, RTLD_NOW);
    ask("the path of an app's library", path, holder);
    snprintf(path, sizeof(path), "%s", name_of(holder, "holder_open"));
    ask("its name", path, holder);
    unlink(link);
    ask("its name without the file", path, holder);
    unlink(copy);
    return 0;
}
