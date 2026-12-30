#include "demo.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/mman.h>

uint32_t NSSymbolDefinitionCountInObjectFileImage(NSObjectFileImage);
const char *NSSymbolDefinitionNameInObjectFileImage(NSObjectFileImage, uint32_t);
uint32_t NSSymbolReferenceCountInObjectFileImage(NSObjectFileImage);
const char *NSSymbolReferenceNameInObjectFileImage(NSObjectFileImage, uint32_t, bool *);
bool NSIsSymbolDefinedInObjectFileImage(NSObjectFileImage, const char *);
void *NSGetSectionDataInObjectFileImage(NSObjectFileImage, const char *, const char *, size_t *);
const char *NSNameOfSymbol(NSSymbol);
int32_t NSVersionOfRunTimeLibrary(const char *);
int32_t NSVersionOfLinkTimeLibrary(const char *);
bool NSAddLibrary(const char *);

static char *read_file(const char *path, size_t *length)
{
    FILE *f = fopen(path, "rb");
    if (!f) exit(1);
    char *bytes = mmap(0, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    *length = fread(bytes, 1, 1 << 20, f);
    fclose(f);
    ((struct mach_header *)bytes)->filetype = MH_BUNDLE;
    return bytes;
}

int main(void)
{
    char path[2048];
    uint32_t size = sizeof(path);
    _NSGetExecutablePath(path, &size);
    strcpy(strrchr(path, '/') + 1, "libdemo.dylib");
    printf("versions %d %d\n", (int)NSVersionOfRunTimeLibrary("demo") == (int)NSVersionOfLinkTimeLibrary("demo"),
           (int)NSVersionOfRunTimeLibrary("demo") != -1);
    printf("add %d\n", NSAddLibrary(path));
    size_t length;
    char *bytes = read_file(path, &length);

    NSObjectFileImage image = 0;
    printf("create %d\n", NSCreateObjectFileImageFromMemory(bytes, length, &image));
    uint32_t definitions = NSSymbolDefinitionCountInObjectFileImage(image), references = NSSymbolReferenceCountInObjectFileImage(image);
    printf("counts %d %d\n", definitions >= 8, references >= 2);
    static const char *const names[] = {"_demo_name", "_demo_counter", "_demo_nothing", "_puts"};
    for (int n = 0; n < 4; ++n) {
        int defined = 0, referenced = 0, tentative = 0;
        for (uint32_t k = 0; k < definitions; ++k) defined += !strcmp(NSSymbolDefinitionNameInObjectFileImage(image, k), names[n]);
        for (uint32_t k = 0; k < references; ++k) {
            bool t = 1;
            referenced += !strcmp(NSSymbolReferenceNameInObjectFileImage(image, k, &t), names[n]);
            tentative += t;
        }
        printf("%s defined %d %d referenced %d tentative %d\n", names[n], defined, NSIsSymbolDefinedInObjectFileImage(image, names[n]), referenced,
               tentative);
    }
    size_t bigger = 7;
    void *text = NSGetSectionDataInObjectFileImage(image, "__TEXT", "__text", &bigger);
    printf("section %d %d", text != 0, bigger > 100);
    bigger = 7;
    text = NSGetSectionDataInObjectFileImage(image, "__TEXT", "__none", &bigger);
    printf(" missing %d %d\n", text != 0, (int)bigger);

    NSModule module = NSLinkModule(image, "made here", NSLINKMODULE_OPTION_PRIVATE | NSLINKMODULE_OPTION_RETURN_ON_ERROR);
    printf("module %d\n", module != 0);
    NSSymbol symbol = NSLookupSymbolInModule(module, "_demo_name");
    printf("symbol %d", symbol != 0);
    const char *name = symbol ? NSNameOfSymbol(symbol) : "none";
    printf(" name %s\n", name ? name : "(null)");
    const char *(*call)(void) = symbol ? (const char *(*)(void))NSAddressOfSymbol(symbol) : 0;
    printf("calls %s\n", call ? call() : "nothing");
    symbol = NSLookupAndBindSymbol("_demo_name");
    name = NSNameOfSymbol(symbol);
    printf("global name %s\n", name ? name : "(null)");
    printf("destroy %d\n", NSDestroyObjectFileImage(image));
    bytes = read_file(path, &length); /* the memory went with the image */
    char last = bytes[length - 1];
    printf("half the size %d\n", NSCreateObjectFileImageFromMemory(bytes, length / 2, &image));
    printf("module %d\n", NSLinkModule(image, "made here", NSLINKMODULE_OPTION_PRIVATE | NSLINKMODULE_OPTION_RETURN_ON_ERROR) != 0);
    printf("destroy %d", NSDestroyObjectFileImage(image));
    printf(" keeps what it was not told of %d\n", bytes[length - 1] == last);
    return 0;
}
