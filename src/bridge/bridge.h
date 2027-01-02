#ifndef S32_BRIDGE_H
#define S32_BRIDGE_H

#include "../cpu/cpu.h"
#include "../gmem.h"

#include <dispatch/dispatch.h>
#include <stddef.h>
#include <stdio.h>
#include <mach/mach_types.h>
#include <mach/clock_types.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>

struct gimage;

struct bridge_def {
    const char *name;
    bridge_fn fn;
    uint32_t data_size;
    void (*data_init)(uint32_t address);
};

typedef uint32_t (*bridge_leaf_fn)(const uint32_t *args);

struct bridge_leaf {
    bridge_fn fn;
    bridge_leaf_fn leaf;
};

/* for an answer in edx:eax */
struct bridge_wide_leaf {
    bridge_fn fn;
    uint64_t (*leaf)(const uint32_t *args);
};

/* leaves the translator can write out at the call */
enum bridge_code { BC_NONE, BC_TOLOWER, BC_TOUPPER, BC_STRLEN, BC_MEMCPY, BC_MEMSET, BC_MEMCMP, BC_STRCMP };
struct bridge_coded {
    bridge_fn fn;
    enum bridge_code code;
};
extern const struct bridge_coded bridge_coded[];
extern const unsigned bridge_coded_count;
extern int bridge_ascii_case; /* no locale in use changes the case of ASCII in its own way */
/* Translated code calls leaves with its own FPCR; code that calculates or calls the system wants the usual one. */
static inline void s32_host_fpcr(void)
{
#ifdef __arm64__
    uint64_t f;
    __asm__ volatile("mrs %0, fpcr" : "=r"(f));
    if (f) __asm__ volatile("msr fpcr, xzr");
#endif
}
uint32_t bridge_strcmp_from(const uint32_t *args, uint32_t from); /* strcmp of strings equal up to there */

extern const struct bridge_leaf bridge_leaves[];
extern const unsigned bridge_leaf_count;
extern const struct bridge_leaf bridge_low_leaves[]; /* these go on at page zero, as the bridges that are not leaves do */
extern const unsigned bridge_low_leaf_count;
extern const struct bridge_leaf bridge_thread_leaves[];
extern const unsigned bridge_thread_leaf_count;
extern const struct bridge_leaf bridge_gl_leaves[];
extern const struct bridge_leaf bridge_cgl_leaves[];
extern const unsigned bridge_cgl_leaf_count;
extern const struct bridge_leaf bridge_objc_leaves[];
extern const unsigned bridge_objc_leaf_count;
extern const struct bridge_leaf bridge_math_leaves[];
extern const unsigned bridge_math_leaf_count;
extern const struct bridge_wide_leaf bridge_math_wide_leaves[];
extern const unsigned bridge_math_wide_leaf_count;
extern const struct bridge_wide_leaf bridge_wide_leaves[];
extern const unsigned bridge_wide_leaf_count;
extern const unsigned bridge_gl_leaf_count;

#define BFN(symbol, function) {symbol, function, 0, NULL}
#define BDATA(symbol, size, init) {symbol, NULL, size, init}
#define BRIDGE(name) static void name(struct gcall *c)

/* counts everything that may change what a GL texture or framebuffer holds, other than draws, clears and blits,
   which gl.c follows to the objects they write */
extern uint64_t s32_gl_epoch;
static inline void s32_gl_changed(void) { __atomic_fetch_add(&s32_gl_epoch, 1, __ATOMIC_RELAXED); }
void s32_gl_drawn(void);
void s32_gl_memory_read(uint32_t base);
int s32_cgl_steady_frames(void);
void s32_gl_one_stage_program(struct gcall *c); /* glCreateShaderProgramv */

typedef void (*bridge_check_fn)(const char *name, const char *library, int weak, int provided);

void bridge_init(void);
void bridge_set_check(bridge_check_fn fn);
int s32_objc_is_host_string_constant(const char *name);
int s32_objc_host_class_exists(const char *name);
void bridge_register(const struct bridge_def *defs, size_t count);
uint32_t bridge_resolve(const char *name, const char *library, int weak);
uint32_t bridge_resolve_call(const char *name, const char *library, int weak, int later);
uint32_t bridge_steam_import(const char *name, const char *library); /* of the steamclient.dylib a program is linked to, or 0 */
void bridge_need_host(void);
uint32_t bridge_fail_soft(const char *name);
uint32_t bridge_lookup(const char *name);
void bridge_not_found(const char *name);
void bridge_print_not_found(FILE *to);
bridge_fn bridge_function(const char *name);
uint32_t bridge_callback(bridge_fn fn, const char *label);
const char *bridge_name(uint32_t id);
int bridge_known(uint32_t id);
void bridge_notify_image_added(struct gimage *image);
bridge_leaf_fn bridge_leaf(uint32_t id);
uint32_t bridge_leaf_general(const char *name, uint32_t *id, const uint32_t *args);
int bridge_faults_low(uint32_t id);
enum bridge_code bridge_code(uint32_t id);
uint64_t (*bridge_wide_leaf(uint32_t id))(const uint32_t *args);
const char *bridge_current_name(const struct gcall *c);
uint32_t bridge_data_alloc(uint32_t size);
uint32_t s32_static_string(const char *text);
void bridge_upp_new(struct gcall *c);
void bridge_upp_dispose(struct gcall *c);
void bridge_upp_invoke0(struct gcall *c);
void bridge_upp_invoke1(struct gcall *c);
void bridge_upp_invoke2(struct gcall *c);
void bridge_upp_invoke3(struct gcall *c);
void bridge_upp_invoke4(struct gcall *c);
void bridge_upp_invoke5(struct gcall *c);
void bridge_upp_invoke6(struct gcall *c);
void bridge_upp_invoke7(struct gcall *c);
uint32_t s32_dyld_all_image_infos(void);
uint32_t s32_dyld_function(unsigned index); /* of those that _dyld_func_lookup knows, 0 after the last */
int s32_sysctlnametomib(const char *name, int *mib, size_t *size);
uint32_t s32_tsd_key_create(uint32_t destructor);
void s32_tlv_exit(void);
uint32_t s32_tsd_offset(void);
uint32_t s32_tlv_register(uint32_t start, uint32_t size);
void s32_host_framework_preload(const char *path);
int s32_is_java(const char *path);
uint32_t s32_steamclient_open(const char *path);
int s32_steamclient_handle(uint32_t handle);
uint32_t s32_steamclient_symbol(const char *name);
int s32_steamclient_dladdr(uint32_t address, uint32_t *fname, uint32_t *fbase, uint32_t *sname, uint32_t *saddr);
void s32_input_script_init(void);
void s32_hid_feed_button(uint32_t button, int down);
void s32_hid_feed_moved(double x, double y);
void s32_hid_feed_key(uint32_t code, int down);
int s32_hid_feed_usage(uint32_t usage, int down);
void s32_hid_events_taken(void);
void s32_hid_warp(double h, double v, double host_x, double host_y, void (^warp)(void));
int s32_event_poll_skip(uint32_t kinds, const void *mode);
void s32_event_poll_done(int got_event, uint32_t kinds); /* the mask that was asked for */
void s32_event_poll_reset(void);
int s32_guest_waits(void);
int s32_event_poll_empty(const void *mode);
int s32_event_wait(const void *mode, double seconds);
void s32_event_peek_found(const void *event);
void s32_input_script_take_delta(int32_t *dx, int32_t *dy);
void s32_input_warp(double h, double v);
int s32_input_scripted(void);
extern int s32_cocoa_loop; /* the program takes its events from NSApp */
void s32_input_hold_point(double h, double v);
void carbon_live_mouse(double *h, double *v);
void carbon_live_mouse_moved(void);
int s32_pointer_now(double *h, double *v); /* on any thread */
void s32_settle_pointer(void);
void s32_input_hold_button(uint32_t button, int down);
void s32_input_hold_key(uint32_t code, int down);
uint64_t s32_sleep_ask(uint64_t left);
void s32_sleep_took(uint64_t left, uint64_t asked, uint64_t took);
int s32_sleep(uint64_t ns, uint64_t *left);

/* Set while a flushed picture waits to be displayed. Calls that programs make while they wait see to it. */
extern void (*s32_picture_waits)(uint64_t rest);
static inline void s32_picture_due(uint64_t rest)
{
    void (*show)(uint64_t) = __atomic_load_n(&s32_picture_waits, __ATOMIC_RELAXED);
    if (__builtin_expect(show != NULL, 0)) show(rest);
}
int bridge_cancel_point_begin(void);
void bridge_cancel_point_end(int enabled);
int s32_thread_start(uint32_t (*run)(void *), void (*finished)(void *), void *opaque, uint32_t argument, uint32_t stack_size,
                     pthread_t *out, void **begins);
void s32_thread_let_begin(void *begins); /* with what s32_thread_start left there and no lock held: it may wait */
void bridge_report_unused(void);
void bridge_app_terminating(void);
void bridge_note_exit(const char *how, int status, uint32_t from); /* the program is about to end this way; from: as for bridge_guest_exit_from, or 0 */
int bridge_imported(const char *name);
void bridge_list(FILE *out);

uint32_t s32_handle_new(uint32_t size, int clear);
uint32_t s32_handle_new_empty(void);
void s32_handle_set_resource_bit(uint32_t h, int on);
void s32_handle_set_state(uint32_t h, uint8_t set);
void s32_process_mac_name(uint8_t out[32]);
void s32_program_mac_name(const char *exe, uint8_t out[32]);
uint32_t s32_rnd_seed_cell(void);
void s32_handle_dispose(uint32_t h);
uint32_t s32_handle_size(uint32_t h);
int32_t s32_handle_resize(uint32_t h, uint32_t size);

void bridge_generated_register(void);
void bridge_libc_register(void);
void bridge_malloc_register(void);
void bridge_stdio_register(void);
void bridge_flush_files(void);
void bridge_system_register(void);
void bridge_pthread_register(void);
void bridge_math_register(void);
void bridge_cxx_register(void);
void bridge_posix_register(void);
void bridge_iokit_register(void);
void bridge_accelerate_register(void);
void bridge_lapack_register(void);
void bridge_zlib_register(void);
void bridge_bzip2_register(void);
void bridge_icu_register(void);
void bridge_curl_register(void);
void bridge_gcd_register(void);
void bridge_longdouble_register(void);
void bridge_signals_register(void);
void bridge_exceptions_register(void);
void bridge_process_register(void);
void bridge_mach_more_register(void);
void bridge_system_calls_register(void);
void bridge_files_more_register(void);
void bridge_attrlist_register(void);
void bridge_net_more_register(void);
void bridge_stdio_more_register(void);
void bridge_libc_more_register(void);
uint32_t s32_signal_handler(int sig);
void s32_guest_abort(const char *what, uint32_t from) __attribute__((noreturn));
uintptr_t s32_signals_host_thread(uint32_t guest);
int s32_signals_with_thread(uint32_t guest, void (*use)(struct gthread *t, void *context), void *context);
uint32_t s32_signals_guest_for_port(uint32_t port);
int s32_signals_thread_state(uint32_t port, uint32_t regs[16], uint8_t fx[288]);
/* another process that runs in this runtime, by its task port */
void s32_show_memory(void);
int s32_other_task(uint32_t task);
int s32_other_read(uint32_t task, uint32_t address, uint32_t size, void *to);
int s32_other_write(uint32_t task, uint32_t address, const void *from, uint32_t size);
int s32_other_region(uint32_t task, uint32_t *address, uint32_t *size, int *prot);
int s32_other_protect(uint32_t task, uint32_t address, uint32_t size, int prot);
void s32_other_thread(uint32_t thread, uint32_t task);
int s32_thread_debug_state(uint32_t thread, uint32_t values[8], int set);
int s32_signals_with_port(uint32_t port, void (*use)(struct gthread *t, void *context), void *context);
void s32_signals_expect_faults(int memory);
void s32_signals_in_fault(struct gthread *t, const struct cpu_fault *f, struct cpu_state *s);
int s32_exception_raise(struct gthread *t, struct cpu_fault *f, struct cpu_state *s);
void s32_exceptions_forget(struct gthread *t);
void s32_exceptions_after_fork(struct gthread *self);
int s32_claim(uint32_t address, uint32_t size, int prot, int replace);
int s32_thread_state_of_fault(struct gthread *t, uint32_t flavor, uint32_t *words, uint32_t *count);
int s32_set_state_of_fault(struct gthread *t, uint32_t flavor, const uint32_t *words, uint32_t count);
uint32_t s32_signals_thread_ports(uint32_t *ports, uint32_t capacity);
const char *s32_home(void);
void s32_os_version(int *minor, int *bugfix);
int s32_os_release(void); /* N of the Mac OS X 10.N the program is told it runs on */
int s32_sdk_release(void); /* N of the 10.N SDK it was linked with, which decides where macOS kept old behaviour for old programs */
const char *s32_os_build(void);
void s32_framework_versions(double *corefoundation, double *foundation, double *appkit);
/* the version of a library ("System" is libSystem.B.dylib) the image was linked against, or UINT32_MAX */
uint32_t s32_linked_version(const struct gimage *image, const char *name);
uint32_t s32_program_malloc(uint32_t size);
float s32_toolbox_version(void);
#define S32_CPU_FAMILY 0x426f69ef
uint64_t s32_time_to_guest(uint64_t host);
uint64_t s32_time_to_host(uint64_t guest);
int s32_time_is_host(void);
static inline void s32_time_field_to_guest(void *base, size_t offset)
{
    uint64_t v;
    memcpy(&v, (char *)base + offset, 8);
    v = s32_time_to_guest(v);
    memcpy((char *)base + offset, &v, 8);
}
static inline void s32_time_field_to_host(void *base, size_t offset)
{
    uint64_t v;
    memcpy(&v, (char *)base + offset, 8);
    v = s32_time_to_host(v);
    memcpy((char *)base + offset, &v, 8);
}
int s32_try_on_main(void (^block)(void));
void s32_main_run_loop(void (*work)(void)); /* the main thread's next run loop does it */
void s32_main_later(void (^block)(void));
void s32_main_later_done(void (^block)(void), dispatch_semaphore_t done); /* signals done when it is over and the block is gone */
void s32_main_now(void (^block)(void)); /* waits for it */
int s32_main_try(void (^block)(void), uint64_t limit); /* waits that long for it to begin; 0 if it did not */
int s32_main_did(dispatch_semaphore_t done, uint64_t limit);
void s32_main_turn(void (^block)(void)); /* dispatch_async for the main queue, also when the program's main loop runs in there */
void s32_main_turn_after(double seconds, void (^block)(void));
int s32_main_queue_enter(void); /* around the program's work from the main queue */
void s32_main_queue_leave(int entered);
void s32_main_until(const void *what, int milliseconds, int (*over)(void *context), void *context);
int s32_main_locks_plainly(void);
int s32_main_lock(pthread_mutex_t *mutex);
int s32_main_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex, int (*wait)(void *context), void *context);
void s32_main_cond_signal(void *cond);
int s32_main_slices(int (*wait)(void *context, uint64_t nanoseconds), void *context, uint64_t limit);
struct s32_condition {
    void *object;
    void (*lock)(void *object), (*unlock)(void *object);
    int (*wait)(void *object, uint64_t nanoseconds);
};
int s32_main_condition(const struct s32_condition *condition, uint64_t limit);
void s32_main_while(void (^wait)(void));
int s32_main_works(void); /* does what waits for the main thread, before that sleeps */
void s32_main_unlocked(void);
void s32_main_waits(pthread_mutex_t *mutex, pthread_cond_t *cond);
int s32_main_has_work(void);
int s32_main_work(void);
kern_return_t s32_semaphore_wait(semaphore_t semaphore, const semaphore_t *signal, const mach_timespec_t *limit);
kern_return_t s32_semaphore_signal_all(semaphore_t semaphore);
kern_return_t s32_semaphore_signal_thread(semaphore_t semaphore, thread_t thread);
extern const void *s32_main_wants;
void s32_bridge_on_main(struct gcall *c, bridge_fn fn);
/* name_main runs the bridge name on the main thread, whichever thread calls it */
#define ON_MAIN(name) static void name##_main(struct gcall *c) { s32_bridge_on_main(c, name); }
const char *s32_system_file(const char *path);
const char *s32_new_file(const char *path);  /* the same for a path where something may be made */
const char *s32_read_file(const char *path); /* and for one whose content is asked for */
const char *s32_program_file(const char *path);
int64_t s32_file_size(const char *path, int64_t size); /* size, or that of the program in whose place the runtime stands */
const char *s32_old_path(const char *path);
void s32_note_settings(const char *path); /* one the program asks for */
unsigned s32_settings_noted(void);
char *s32_settings_file(unsigned k);
int s32_settings_name(uint32_t width, uint32_t height); /* the preferences or a file noted holds both numbers */
const char *s32_library_file(const char *path, char *out, size_t size);
void s32_library_ready(const char *path);
void s32_library_any_domain(void); /* the program named no domain and gets the Application Support folder of the user */
const char *s32_library_folder(const char *path);
int s32_library_behind(const char *path, char *out, size_t size); /* the folder whose names a program finds in this one too */
int s32_access(const char *path, int mode); /* a folder where s32_new_file can make something counts as writable */
int s32_chdir(int result);                  /* after the working folder changed */
void s32_note_missing(const char *path);
void s32_note_closed(const char *path); /* errno says that this user may not read it */
char *s32_shell_command(const char *command);
int s32_attached_disk(const char *command, char *folder, char *answer); /* both hold PATH_MAX */
/* from: an address in the program, or this */
#define S32_MAIN_RETURNED 1
void bridge_guest_exit_from(int status, uint32_t from) __attribute__((noreturn));
void s32_note_refused(const char *path);    /* names a path in the log that errno says this user may not change */
void s32_note_unwritable(const char *path); /* the same when no errno tells why it could not be written */
struct stat;
void s32_stat_out(uint32_t address, const struct stat *s, int wide);
uint32_t s32_dir_adopt(void *host);
void *s32_dir_host(uint32_t guest);
void s32_add_exit_handler(uint32_t function, uint32_t argument, int with_argument);
struct tm;
void s32_tm_to_guest(const struct tm *h, uint32_t address);
void s32_tm_from_guest(uint32_t address, struct tm *h);
void bridge_objc_register(void);
void bridge_carbon_core_register(void);
void bridge_carbon_services_register(void);
void bridge_carbon_avl_register(void);
void bridge_carbon_files_register(void);
void bridge_carbon_fsspec_register(void);
void bridge_carbon_aliases_register(void);
void bridge_carbon_folders_register(void);
void bridge_carbon_resources_register(void);
void bridge_ns_functions_register(void);
void bridge_ns_tables_register(void);
void bridge_corevideo_register(void);
void bridge_coremedia_register(void);
void bridge_carbon_misc_register(void);
void bridge_ot_utilities_register(void);
void bridge_open_transport_register(void);
void bridge_glut_register(void);
void bridge_glut_draw_register(void);
void bridge_glut_tubes_register(void);
void bridge_glu_context_register(void);
void bridge_agl_memory_register(void);
void bridge_video_decode_register(void);
void bridge_opencl_register(void);
void bridge_address_book_register(void);
void bridge_javascript_register(void);
void bridge_xpc_register(void);
void bridge_compression_register(void);
void bridge_java_register(void);
void bridge_draw_sprocket_register(void);
void bridge_vimage_register(void);
void bridge_power_register(void);
void bridge_carbon_events_register(void);
void bridge_carbon_windows_register(void);
void bridge_carbon_menus_register(void);
void bridge_carbon_collections_register(void);
void bridge_carbon_controls_register(void);
void bridge_carbon_hiview_register(void);
void bridge_carbon_control_text_register(void);
void bridge_carbon_appearance_register(void);
void bridge_carbon_control_views_register(void);
void bridge_carbon_control_hiviews_register(void);
void bridge_carbon_control_rest_register(void);
void bridge_carbon_hiobject_register(void);
void bridge_carbon_drag_toolbar_register(void);
void bridge_carbon_ui_misc_register(void);
void bridge_carbon_displays_register(void);
void bridge_graphics_register(void);
void bridge_cf_register(void);
void bridge_audio_register(void);
void bridge_quicktime_register(void);
void bridge_quicktime_prewarm(void);
void bridge_text_register(void);
void bridge_colorsync_register(void);
void bridge_printing_register(void);
void bridge_carbon_textedit_register(void);
void bridge_carbon_dialogs_register(void);
void bridge_cg_events_register(void);
void bridge_carbon_lists_register(void);
void bridge_carbon_tsm_register(void);
void bridge_nav_services_register(void);
void bridge_mlte_register(void);
void bridge_data_browser_register(void);
void bridge_color_picker_register(void);
void bridge_icons_register(void);
void bridge_security_register(void);
void bridge_aec_register(void);
void bridge_cfm_register(void);

static inline uint32_t A(const struct gcall *c, unsigned i)
{
    return c->args[i];
}

static inline const char *AS(const struct gcall *c, unsigned i)
{
    return (const char *)gp(c->args[i]);
}

static inline void *AP(const struct gcall *c, unsigned i)
{
    return gp(c->args[i]);
}

static inline double AD(const struct gcall *c, unsigned i)
{
    double v;
    memcpy(&v, &c->args[i], 8);
    return v;
}

static inline float AF(const struct gcall *c, unsigned i)
{
    float v;
    memcpy(&v, &c->args[i], 4);
    return v;
}

static inline int64_t AQ(const struct gcall *c, unsigned i)
{
    int64_t v;
    memcpy(&v, &c->args[i], 8);
    return v;
}

static inline void R32(struct gcall *c, uint32_t v)
{
    c->eax = v;
}

static inline void R64(struct gcall *c, uint64_t v)
{
    c->eax = (uint32_t)v;
    c->edx = (uint32_t)(v >> 32);
}

static inline void RD(struct gcall *c, double v)
{
    c->fp = 1;
    c->fpv = v;
}

void guest_set_errno(int value);
int guest_errno_value(void);
uint32_t guest_errno_address(void);
int bridge_errno_to_guest(int host);

extern int s32_trace_gate;

#endif
