#ifndef S32_HOST_H
#define S32_HOST_H

#include "bridge/bridge.h"

struct launch;

/* What needs the frameworks. In the arm64 build it is a library of its own, opened when a program first asks for one of
   its functions, so a program that uses the C library alone starts without a single framework. */
struct s32_host {
    void (*register_bridges)(void);
    int (*selftest)(int argc, char **argv);
    int (*check)(const char *target, const char *program, const char *logical, int script);
    int (*launch)(struct launch *out);
    char *(*bundle_executable)(const char *path);
    int (*script_prepared)(const char *bundle);
    void (*bundle_info)(const char *bundle, char *identifier, size_t identifier_size, char *version, size_t version_size);
    void (*bundle_releases)(const char *bundle, int *least, int *sdk);
    void (*not_loaded)(const char *why);
    void (*quicktime_prewarm)(void);
    void (*frameworks_loaded)(void);
    uint32_t (*recorded_constant)(const char *symbol);
    uint32_t (*string_constant)(const char *symbol);
    int (*is_constant)(const char *symbol);
    size_t (*fold_name)(const char *name, size_t length, uint16_t *key, size_t room);
    void (*note_list)(const char *folder, const char *name);
    uint32_t (*steamclient_open)(const char *path);
    int (*steamclient_handle)(uint32_t handle);
    uint32_t (*steamclient_symbol)(const char *name);
    int (*steamclient_dladdr)(uint32_t address, uint32_t *fname, uint32_t *fbase, uint32_t *sname, uint32_t *saddr);
    void (*display_mode)(uint32_t *width, uint32_t *height, uint32_t *depth);
    void (*display_native)(uint32_t *width, uint32_t *height);
    void (*display_switch)(uint32_t width, uint32_t height, uint32_t depth);
    void (*gl_drawn)(void);
    int (*steady_frames)(void);
    int (*saved_setting)(const char *name, int otherwise);
    int (*title_bar_height)(void);
    void (*mouse)(char *out, size_t size);
    void (*main_run_loop)(void (*work)(void));
    const struct bridge_leaf *gl_leaves;
    const unsigned *gl_leaf_count;
    const struct bridge_leaf *cgl_leaves;
    const unsigned *cgl_leaf_count;
    const struct bridge_leaf *objc_leaves;
    const unsigned *objc_leaf_count;
#ifdef S32_MGL
    bridge_fn (*mgl_bridge)(const char *name, int *deferred);
    void *(*mgl_sync)(void);
    int (*mgl_presync)(void);
    void (*mgl_postsync)(int invalidate);
    void (*mgl_glu)(struct gcall *c, bridge_fn fn);
    void (*mgl_missing)(struct gcall *c);
    void (*mgl_shaders)(char *out, size_t size);
    bridge_leaf_fn (*mgl_leaf)(const char *name);
#endif
};

extern const struct s32_host *s32_host; /* NULL until it is opened */
const struct s32_host *s32_host_open(void);
const struct s32_host *s32_host_try(void); /* NULL when it cannot be opened now */
void s32_host_prepare(void);
void s32_host_before_threads(void);
void s32_host_before_fork(void);
void s32_host_descriptors(uint64_t most);
void s32_early_imports(void);
void s32_at_exit(void (*work)(void)); /* our own atexit, which s32_exit runs in any case */
/* Steam's library takes itself apart in exit() while its thread still works in it; with this, the process ends without
   the frameworks' own handlers. */
void s32_leave_early(void);
int s32_leaves_early(void);
__attribute__((noreturn)) void s32_exit(int status);
void *s32_symbol(const char *name);
#define S32_SYMBOL(type, name) (*({ static type *at; if (!at) at = s32_symbol(name); at; }))

#endif
