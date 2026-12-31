// library: part.c
// The functions that programs used before dlopen.
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int here(int x) { return 3 * x; }

static const char *name(const char *path) { return !path ? "none" : strrchr(path, '/') ? strrchr(path, '/') + 1 : path; }

int main(int argc, char **argv)
{
    printf("defined %d %d %d\n", NSIsSymbolNameDefined("_here"), NSIsSymbolNameDefined("_strlen"), NSIsSymbolNameDefined("_there is no such thing"));
    NSSymbol symbol = NSLookupAndBindSymbol("_here");
    int (*function)(int) = NSAddressOfSymbol(symbol);
    printf("the program's %d, in %s\n", function(14), name(NSLibraryNameForModule(NSModuleForSymbol(symbol))));
    symbol = NSLookupAndBindSymbolWithHint("_strlen", "libSystem");
    size_t (*length)(const char *) = NSAddressOfSymbol(symbol);
    printf("the system's %d\n", (int)length("seven.."));
    char path[4096];
    snprintf(path, sizeof(path), "%.*s/libpart.dylib", (int)(strrchr(argv[0], '/') - argv[0]), argv[0]);
    const struct mach_header *image = NSAddImage(path, NSADDIMAGE_OPTION_RETURN_ON_ERROR);
    printf("image %d, %s %s\n", image && image->magic == MH_MAGIC_64, NSIsSymbolNameDefinedInImage(image, "_part_value") ? "has it" : "has it not",
           NSIsSymbolNameDefinedInImage(image, "_here") ? "has it" : "has it not");
    printf("nothing %d\n", NSAddImage("/nowhere/at/all.dylib", NSADDIMAGE_OPTION_RETURN_ON_ERROR) != NULL);
    NSObjectFileImage file;
    printf("no file %d\n", NSCreateObjectFileImageFromFile("/nowhere/at/all.bundle", &file) == NSObjectFileImageSuccess);
    return 0;
}
