// link: --format classic -image_base 0x8ff00000
/* A program that imports nothing and lies above dyld, as the wrappers of some games do. It gets at everything through
   the two pointers in __DATA,__dyld, and finds dyld's header by the first of them. */
#include <mach-o/loader.h>
#include <stdint.h>

#pragma clang attribute push(__attribute__((no_stack_protector)), apply_to = function)

typedef int (*lookup_function)(const char *name, void **address);
static int (*print)(const char *format, ...);
static void (*leave)(int status);

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) ++a, ++b;
    return *a == *b;
}

static const uint32_t *dyld_section(const struct mach_header *header)
{
    const struct load_command *command = (const struct load_command *)(header + 1);
    for (uint32_t k = 0; k < header->ncmds; ++k) {
        const struct segment_command *segment = (const struct segment_command *)command;
        const struct section *sections = (const struct section *)(segment + 1);
        for (uint32_t n = 0; command->cmd == LC_SEGMENT && n < segment->nsects; ++n)
            if (same(sections[n].sectname, "__dyld")) return (const uint32_t *)sections[n].addr;
        command = (const struct load_command *)((const char *)command + command->cmdsize);
    }
    return 0;
}

void exit(int status) { leave(status); }

int main(void)
{
    const uint32_t *pointers = dyld_section((const struct mach_header *)0x8ff00000);
    lookup_function lookup = (lookup_function)pointers[1];
    void *(*open_library)(const char *, int) = 0, *(*find)(void *, const char *) = 0;
    int (*close_library)(void *) = 0;
    int found = lookup("__dyld_dlopen", (void **)&open_library) + lookup("__dyld_dlsym", (void **)&find) +
                lookup("__dyld_dlclose", (void **)&close_library);
    const struct mach_header *dyld = (const struct mach_header *)(pointers[0] - 0x1000);
    int there = dyld->magic == MH_MAGIC;
    void *system = open_library("/usr/lib/libSystem.B.dylib", 1);
    print = (int (*)(const char *, ...))find(system, "printf");
    leave = (void (*)(int))find(system, "exit");
    print("functions %d, dyld's header %d, a dynamic linker %d\n", found, there, dyld->filetype == MH_DYLINKER);
    print("lookup at its fixed place %d\n", pointers[1] == (uint32_t)dyld + 0x1008);

    const struct load_command *command = (const struct load_command *)(dyld + 1);
    uint32_t low = 0, high = 0, entry = 0;
    for (uint32_t k = 0; k < dyld->ncmds; ++k) {
        const struct segment_command *segment = (const struct segment_command *)command;
        if (command->cmd == LC_SEGMENT && same(segment->segname, "__TEXT")) {
            low = segment->vmaddr;
            high = low + segment->vmsize;
        }
        if (command->cmd == LC_UNIXTHREAD) entry = ((const uint32_t *)command)[4 + 10];
        command = (const struct load_command *)((const char *)command + command->cmdsize);
    }
    const uint32_t functions[] = {pointers[0], pointers[1], (uint32_t)open_library, (uint32_t)find, (uint32_t)close_library, entry};
    print("in dyld's text");
    for (int k = 0; k < 6; ++k) print(" %d", functions[k] >= low && functions[k] < high);
    print("\nclosed %d\n", close_library(system));
    return 0;
}

#pragma clang attribute pop
