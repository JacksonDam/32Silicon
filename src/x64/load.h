#ifndef S32_X64_LOAD_H
#define S32_X64_LOAD_H

#include "x64.h"

#include <mach-o/loader.h>
#include <spawn.h>

struct x64_image;

struct x64_library {
    char *name;
    struct x64_image *image; /* one of the program's */
    void *system; /* or what dlopen gave */
    int weak, reexport, upward;
};

struct x64_image {
    struct x64_image *next;
    char *path, *install_name;
    const struct mach_header_64 *header;
    intptr_t slide;
    uint64_t start, end; /* in memory */
    unsigned nlibraries, nrpaths, nsegments;
    struct x64_library *library;
    char **rpath;
    const struct segment_command_64 **segment;
    const struct symtab_command *symtab;
    const struct dysymtab_command *dysymtab;
    const struct dyld_info_command *info;
    const struct linkedit_data_command *fixups, *trie, *functions;
    uint32_t *function_starts; /* distances from start */
    uint32_t nfunctions;
    const struct nlist_64 *symbols;
    const char *strings;
    uint32_t *names; /* the external symbols by hash, for an image without a list of exports */
    uint32_t names_size;
    struct x64_image *loader; /* the image that wanted this one */
    uint64_t entry; /* from LC_UNIXTHREAD */
    uint64_t entry_offset, stack_size;
    uint32_t sdk, least; /* versions of macOS */
    unsigned long thread_key;
    uint64_t thread_start, thread_size, thread_filled;
    int has_threads, bound, objc, initialised, users, remaps;
    uint64_t device, inode;
};

extern struct x64_image *x64_images, *x64_program;
extern char x64_load_error[1024];

/* With its libraries, ready to run. system NULL: name is a path; otherwise as dlopen, and *system is set for one of the system's.
   NULL: x64_load_error says why. */
struct x64_image *x64_load(const char *name, struct x64_image *loader, void **system);
struct x64_image *x64_loaded(const char *name, struct x64_image *loader, int *there); /* only looks; *there: the file is */
struct x64_image *x64_open_library(const char *name, struct x64_image *loader, void **system); /* not bound yet */
void x64_initialise(struct x64_image *image);
void x64_start_engine(void);
uint64_t x64_export(struct x64_image *image, const char *name); /* 0: none */
uint64_t x64_export_linked(struct x64_image *image, const char *name); /* in its libraries as well */
uint64_t x64_system_symbol(void *library, const char *name); /* library NULL: any */
struct x64_image *x64_image_at(uint64_t address);
const char *x64_symbol_at(uint64_t address, uint64_t *start, struct x64_image **image);
const struct section_64 *x64_section(const struct x64_image *image, const char *segment, const char *section);
void x64_loader_lock(int take);
int x64_has_code(const char *path); /* for 64-bit Intel, in this file */
int x64_is_system(const char *path);
extern void (*x64_image_added)(struct x64_image *image);
extern const char *x64_shown_path; /* what the program is to take for its path when its file has been moved aside */
extern void (*x64_looked_up)(const struct x64_image *image, const char *name, const char *library, int found, int weak); /* set: a check, which goes on without a library */

/* check.c: x64_check for the app, with the output of 32silicon --check */
int x64_check_json(const char *path);

/* children.c */
#define X64_RUN "--x64silicon-run" /* before the program's path, for a start without x64_start */
int x64_is_intel(const char *path); /* a program that has code for Intel only */
int x64_start(int *pid, const char *program, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attributes, short more, char *const *argv, char *const *envp,
              const char *how);
void x64_started(void);
extern const struct x64_replacement x64_child_functions[];
extern const struct x64_replacement x64_module_functions[]; /* modules.c */

/* bundles.m */
void x64_not_loaded(const char *why); /* tells who opened the app */
void x64_bundles_start(void);
void x64_bundle_of(const char *path);
extern const struct x64_replacement x64_bundle_functions[];

/* before.c */
uint64_t x64_before(uint64_t function, const void *code, size_t count, uint64_t ours); /* 0: it cannot be done */
void x64_double_buffers(struct x64_image *image);

/* swift.m */
uint64_t x64_swift_symbol(const char *path, const char *name); /* what a library of Swift gets instead, or 0 */
void x64_swift_image(struct x64_image *image);
extern const struct x64_replacement x64_swift_functions[];

/* replaced.c */
extern const struct x64_replacement x64_functions[];
uint64_t x64_replaced_data(const char *name); /* variables that an Intel program sees with other values */
int x64_thread_variable(struct x64_cpu *c);
int x64_thread_place(uint64_t variable, unsigned long *key, uint64_t *offset); /* 1: a variable of each thread, offset in what key has */

#endif
