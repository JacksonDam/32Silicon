/* Reaching dyld's functions the way old copy protection does: through the symbol table at dyld's fixed address */
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern const char *NSNameOfSymbol(NSSymbol);
typedef int (*lookup_function)(const char *name, void **address);
typedef void (*bind_function)(const char *name, void **address, NSModule *module);

int main(void)
{
    const char *base = (const char *)0x8fe00000;
    const struct mach_header *header = (const struct mach_header *)base;
    printf("magic %d cpu %d type %d\n", header->magic == MH_MAGIC, header->cputype == CPU_TYPE_I386, header->filetype == MH_DYLINKER);
    const struct load_command *command = (const struct load_command *)(header + 1);
    const struct segment_command *text = NULL, *linkedit = NULL;
    lookup_function lookup = NULL;
    for (uint32_t k = 0; k < header->ncmds; ++k) {
        const struct segment_command *segment = (const struct segment_command *)command;
        if (command->cmd == LC_SEGMENT && !strcmp(segment->segname, "__TEXT")) text = segment;
        if (command->cmd == LC_SEGMENT && !strcmp(segment->segname, "__LINKEDIT")) linkedit = segment;
        if (command->cmd == LC_ID_DYLINKER) printf("name %s\n", (const char *)command + ((const struct dylinker_command *)command)->name.offset);
        if (command->cmd == LC_SYMTAB && text && linkedit) {
            const struct symtab_command *table = (const struct symtab_command *)command;
            const char *file = base + linkedit->vmaddr - text->vmaddr - linkedit->fileoff;
            const struct nlist *symbols = (const struct nlist *)(file + table->symoff);
            for (uint32_t s = 0; s < table->nsyms; ++s)
                if (!strcmp(file + table->stroff + symbols[s].n_un.n_strx, "_dyld_func_lookup")) lookup = (lookup_function)symbols[s].n_value;
        }
        command = (const struct load_command *)((const char *)command + command->cmdsize);
    }
    printf("text at its place %d, commands end %d, lookup %d\n", text && text->vmaddr == (uint32_t)base,
           (const char *)command == (const char *)(header + 1) + header->sizeofcmds, lookup != NULL);
    if (!lookup) return 1;
    bind_function bind = NULL;
    int found = lookup("__dyld_lookup_and_bind", (void **)&bind);
    printf("lookup_and_bind %d %d\n", found, bind != NULL);
    pid_t (*process)(void) = NULL;
    bind("_getpid", (void **)&process, NULL);
    printf("getpid %d\n", process && process() == getpid());
    /* Quake 4 starts with these */
    const struct mach_header *(*add_image)(const char *, unsigned long) = NULL;
    NSSymbol (*in_image)(const struct mach_header *, const char *, unsigned long) = NULL;
    void *(*address_of)(NSSymbol) = NULL;
    found = lookup("__dyld_NSAddImage", (void **)&add_image) + lookup("__dyld_NSLookupSymbolInImage", (void **)&in_image) +
            lookup("__dyld_NSAddressOfSymbol", (void **)&address_of);
    const struct mach_header *system = add_image("/System/Library/Frameworks/System.framework/System", NSADDIMAGE_OPTION_RETURN_ON_ERROR);
    NSSymbol symbol = in_image(system, "_getpid", NSLOOKUPSYMBOLINIMAGE_OPTION_BIND | NSLOOKUPSYMBOLINIMAGE_OPTION_RETURN_ON_ERROR);
    process = address_of(symbol);
    printf("images %d getpid %d", found, process && process() == getpid());
    const struct nlist *entry = (const struct nlist *)symbol;
    process = (pid_t (*)(void))entry->n_value;
    printf(" out of the symbol %d %d, its name %s\n", entry->n_type == (N_SECT | N_EXT), process() == getpid(), NSNameOfSymbol(symbol));
    static const char *const names[] = {"__dyld_NSIsSymbolNameDefined", "__dyld_NSLookupSymbolInModule", "__dyld_install_handlers",
                                        "__dyld_link_edit_error", "__dyld_unlink_module", "__dyld_dlopen", "__dyld_dladdr"};
    for (int k = 0; k < 7; ++k) {
        void *function = NULL;
        if (!lookup(names[k], &function) || !function) printf("no %s\n", names[k]);
    }
    void *missing = (void *)1;
    found = lookup("__dyld_no_such_function", &missing);
    printf("missing %d %d\n", found, missing != NULL);
    return 0;
}
