/* Reaching dyld's functions the way old copy protection does: through the symbol table at dyld's fixed address */
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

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
    void *missing = (void *)1;
    found = lookup("__dyld_no_such_function", &missing);
    printf("missing %d %d\n", found, missing != NULL);
    return 0;
}
