// link: --format classic -image_base 0x8ff00000
/* A wrapper that imports nothing puts another program into memory, where that belongs, and has dyld start it: it jumps to
   the address in the LC_UNIXTHREAD of dyld's header with the program's header below argc on the stack. */
#include <fcntl.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <sys/mman.h>

#pragma clang attribute push(__attribute__((no_stack_protector)), apply_to = function)

typedef int (*lookup_function)(const char *name, void **address);
static void (*leave)(int);

void exit(int status) { leave(status); }

static const struct load_command *find_command(const struct mach_header *header, uint32_t kind, const char *segment)
{
    const struct load_command *command = (const struct load_command *)(header + 1);
    for (uint32_t k = 0; k < header->ncmds; ++k) {
        const char *name = ((const struct segment_command *)command)->segname;
        int same = 1;
        for (int n = 0; segment && same && (!n || segment[n - 1]); ++n) same = segment[n] == name[n];
        if (command->cmd == kind && same) return command;
        command = (const struct load_command *)((const char *)command + command->cmdsize);
    }
    return 0;
}

int main(int argc, char **argv)
{
    const struct segment_command *data = (const void *)find_command((const void *)0x8ff00000, LC_SEGMENT, "__DATA");
    const uint32_t *pointers = (const uint32_t *)((const struct section *)(data + 1))->addr;
    lookup_function lookup = (lookup_function)pointers[1];
    void *(*open_library)(const char *, int), *(*find)(void *, const char *);
    lookup("__dyld_dlopen", (void **)&open_library);
    lookup("__dyld_dlsym", (void **)&find);
    void *system = open_library("/usr/lib/libSystem.B.dylib", 1);
    leave = (void (*)(int))find(system, "exit");
    int (*print)(const char *, ...) = (int (*)(const char *, ...))find(system, "printf");
    int (*open_file)(const char *, int) = (int (*)(const char *, int))find(system, "open");
    char *(*folder)(char *) = (char *(*)(char *))find(system, "dirname");
    int (*write_to)(char *, unsigned long, const char *, ...) = (int (*)(char *, unsigned long, const char *, ...))find(system, "snprintf");
    void *(*map)(void *, unsigned long, int, int, int, long long) =
        (void *(*)(void *, unsigned long, int, int, int, long long))find(system, "mmap");
    long (*read_at)(int, void *, unsigned long, long long) = (long (*)(int, void *, unsigned long, long long))find(system, "pread");

    static char path[1024];
    static uint32_t file[1024];
    write_to(path, sizeof(path), "%s/plug_memory/inner", folder(argv[0]));
    int fd = open_file(path, O_RDONLY);
    if (fd < 0 || read_at(fd, file, sizeof(file), 0) != sizeof(file)) {
        print("no program at %s\n", path);
        return 1;
    }
    const struct mach_header *program = (const struct mach_header *)file, *header = 0;
    const struct load_command *command = (const struct load_command *)(program + 1);
    for (uint32_t k = 0; k < program->ncmds; ++k) {
        const struct segment_command *s = (const struct segment_command *)command;
        if (command->cmd == LC_SEGMENT && s->initprot) {
            void *at = map((void *)s->vmaddr, s->vmsize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
            if (at != (void *)s->vmaddr) print("no memory at %#x\n", s->vmaddr);
            read_at(fd, at, s->filesize, s->fileoff);
            if (!s->fileoff) header = at;
        }
        command = (const struct load_command *)((const char *)command + command->cmdsize);
    }
    const struct mach_header *dyld = (const struct mach_header *)(pointers[0] - 0x1000);
    const uint32_t *thread = (const uint32_t *)find_command(dyld, LC_UNIXTHREAD, 0);
    print("arguments %d, dyld's start %d\n", argc, thread != 0);
    if (!thread) return 1;
    uint32_t *stack = (uint32_t *)argv - 2, start = thread[4 + 10];
    stack[0] = (uint32_t)header;
    __asm__ volatile("movl %0, %%esp\n\tjmp *%1" : : "r"(stack), "r"(start));
    __builtin_unreachable();
}

#pragma clang attribute pop
