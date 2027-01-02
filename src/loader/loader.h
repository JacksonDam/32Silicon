#ifndef S32_LOADER_H
#define S32_LOADER_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

struct gimage;

struct gdep {
    char *name;
    int weak;
    int reexport;
    int upward;
    struct gimage *image;
};

struct gsection {
    char segname[17];
    char sectname[17];
    uint32_t addr;
    uint32_t size;
    uint32_t offset;
    uint32_t flags;
    uint32_t reserved1;
    uint32_t reserved2;
};

struct gsegment {
    char name[17];
    uint32_t vmaddr;
    uint32_t vmsize;
    uint32_t fileoff;
    uint32_t filesize;
    int maxprot;
    int initprot;
};

struct gexport {
    const char *name;
    uint32_t hash;
    uint32_t address;
    uint32_t flags;
    struct gdep *reexport_from;
    const char *reexport_name;
    int weak;
};

struct gimage {
    char *path;
    char *install_name;
    uint32_t filetype;
    uint32_t flags;
    uint32_t slide;
    uint32_t header;
    uint32_t low;
    uint32_t high;
    uint32_t entry;
    int entry_is_main;
    const uint8_t *file;
    size_t file_size;
    void *mapping;
    size_t mapping_size;
    dev_t device;
    ino_t inode;
    struct timespec changed;
    uint8_t contents[32]; /* what identifies the file's bytes, if known */
    int known;
    const struct symtab_command *symtab;
    const struct dysymtab_command *dysymtab;
    const struct dyld_info_command *dyld_info;
    uint32_t init_routine;
    struct gsegment *segments;
    unsigned nsegments;
    struct gsection *sections;
    unsigned nsections;
    struct gdep *deps;
    unsigned ndeps;
    char **rpaths;
    unsigned nrpaths;
    struct gimage *parent;
    struct gexport *exports;
    unsigned export_capacity;
    unsigned export_count;
    int initialized;
    int bound;
    int runtime;
    int protected_;
    int observed;
    int inserted;
    int heap_mapping;
    int file_pages;    /* what is only read may be the file's pages */
    int in_memory;     /* the program that ran before has loaded it */
    uint32_t shared;   /* bytes that are */
    int index;
    int permanent;    /* not from dlopen: it stays loaded, with all it needs */
    unsigned opened;  /* dlopen calls that dlclose has not matched */
    unsigned order;   /* when it was initialized */
    struct gimage **uses; /* libraries it found symbols in without linking to them */
    unsigned nuses;
    int by_bundle;        /* one of those is a CFBundle's */
    int stays;            /* the program wants to go on reading its memory */
    uint32_t guest_path;
    struct gimage *next;
    struct gimage *closed; /* the one that was closed before this one */
};

struct gprocess {
    uint32_t argc;
    uint32_t argv;
    uint32_t envp;
    uint32_t apple;
    uint32_t argc_cell;
    uint32_t argv_cell;
    uint32_t environ_cell;
    uint32_t progname_cell;
    uint32_t program_vars;
    char *executable_path;
};

extern struct gimage *loader_images;
extern struct gimage *loader_main;
extern struct gprocess loader_process;
extern int loader_check_only;
extern unsigned loader_changes; /* counts what comes and goes in loader_images */

/* held while a library comes or goes, also while its code runs for that */
void loader_lock(void);
void loader_unlock(void);

int loader_load_main(const char *path);
char *loader_runtime_file(const char *name);
int loader_file_has_i386(const char *path);
const char *loader_foreign_code(const char *path);
struct gimage *loader_load_memory(const char *name, const void *bytes, size_t size, struct gimage *requester);
void loader_run_inserted_initializers(void);
struct gimage *loader_dlopen(const char *path, struct gimage *requester, int *created);
int loader_dlclose(struct gimage *image);
extern void (*loader_closing_hook)(struct gimage *image);
void loader_add_argument(const char *text); /* after those the program is started with */
int loader_setup_process(int argc, char **argv, char **envp);
void loader_run_initializers(struct gimage *image);
void loader_run_terminators(void);
uint32_t loader_lookup(struct gimage *image, const char *name);
uint32_t loader_lookup_with_linked(struct gimage *image, const char *name);
uint32_t loader_lookup_global(const char *name);
uint32_t loader_lookup_support(const char *name);
const struct gsection *loader_section(const struct gimage *image, const char *segname,
                                      const char *sectname);
struct gimage *loader_image_at(uint32_t address);
struct gimage *loader_closed_image_at(uint32_t address);
void loader_each_library(void (*use)(const struct gimage *image, int closed));
int loader_only_code_below(uint32_t end);
unsigned loader_image_count(void);
uint32_t loader_dyld_image(void);
/* where things are in dyld: the first two places never changed on i386 */
enum { DYLD_BINDER = 0x1000, DYLD_LOOKUP = 0x1008, DYLD_START = 0x1010, DYLD_FUNCTIONS = 0x1018 };
uint32_t loader_dyld_function(unsigned index);
uint32_t loader_start_in_memory(uint32_t address, uint32_t stack);
struct gimage *loader_image_index(unsigned index);
const char *loader_symbol_for(uint32_t address, uint32_t *offset);
uint32_t loader_local_symbol(const struct gimage *image, const char *name);
void loader_add_image_observer(void (*fn)(struct gimage *image));
struct gimage *loader_binding_image(void);
int loader_is_system_path(const char *path);
int loader_defines(const char *name);
void loader_each_undefined(const struct gimage *image,
                           void (*fn)(const struct gimage *image, const char *name, const char *library, int weak,
                                      void *context),
                           void *context);

#endif
