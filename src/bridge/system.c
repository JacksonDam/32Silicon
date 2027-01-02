#include "shown_folder.h"
#include "bridge.h"
#include "longtail.h"
#include "format.h"
#include "directories.h"
#include "gabi.h"
#include "handles.h"
#include "objc.h"
#include "window.h"
#include "../ending.h"
#include "../record.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"
#include "../fork_locks.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <sys/ptrace.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/fat.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/semaphore.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/sockio.h>
#include <sys/uio.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <cpuid.h>
#endif

static int fail_errno(struct gcall *c, int result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
    return result;
}

struct exit_handler {
    uint32_t function;
    uint32_t argument;
    int with_argument;
    uint32_t library; /* an address in the library it belongs to */
};

static struct exit_handler *exit_handlers;
static int exit_handler_count, exit_handler_room;
static pthread_mutex_t exit_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

void bridge_note_exit(const char *how, int status, uint32_t from)
{
    char where[512] = "";
    if (from) cpu_describe(where, sizeof(where), from - 1);
    int returned = from == S32_MAIN_RETURNED || !strncmp(where, "start+", 6) || !strncmp(where, "_start+", 7);
    int shown = getenv("S32_EXIT_BACKTRACE") != NULL, failed = status && (shown || (s32_log_in_file() && s32_record_running()));
    if (failed && !strcmp(how, "exit")) bridge_flush_files(); /* exit() would, but only after the report */
    if (failed && (shown || !returned)) cpu_report_end(how);
    else if (failed) s32_end_report(0, 0, 0);
    else if (!returned && s32_log_in_file() && s32_record_early()) cpu_report_current(how);
    s32_record_exit_from(how, status, returned ? "the end of main" : where);
}

static pthread_t ending_thread;
static pid_t ending;
static int ending_status;

/* Objects that a thread still uses are destroyed while the program ends: that thread waits for the end instead of crashing it. */
void s32_leave_to_exit(const char *what)
{
    if (__atomic_load_n(&ending, __ATOMIC_ACQUIRE) != getpid() || pthread_equal(ending_thread, pthread_self())) return;
    char line[256];
    snprintf(line, sizeof(line), "32silicon: %s in another thread while the program ended\n", what);
    s32_log_write(line);
    sleep(2);
    s32_record_write();
    _exit(ending_status);
}

static void end_program(const char *how, int status, uint32_t from)
{
    bridge_note_exit(how, status, from);
    if (ending != getpid()) {
        ending_thread = pthread_self();
        ending_status = status;
        __atomic_store_n(&ending, getpid(), __ATOMIC_RELEASE);
    }
    s32_tlv_exit();
    s32_lock_for_program(&exit_lock);
    while (exit_handler_count > 0) {
        struct exit_handler h = exit_handlers[--exit_handler_count];
        if (h.with_argument) cpu_call(h.function, &h.argument, 1);
        else cpu_call(h.function, NULL, 0);
    }
    loader_run_terminators();
    s32_unlock(&exit_lock);
    bridge_report_unused();
}

__attribute__((noreturn)) static void guest_exit(int status, uint32_t from)
{
    end_program("exit", status, from);
    s32_exit(status);
}

/* [NSApp terminate:] ends in the host's exit() */
static void after_terminate(void)
{
    end_program("terminate", 0, 0);
    if (s32_leaves_early()) s32_exit(0);
}

void bridge_app_terminating(void) { atexit(after_terminate); }

void bridge_guest_exit(int status)
{
    guest_exit(status, 0);
}

void bridge_guest_exit_from(int status, uint32_t from)
{
    guest_exit(status, from);
}

BRIDGE(b_exit) { guest_exit((int)A(c, 0), c->ret); }

BRIDGE(b__exit)
{
    bridge_note_exit("_exit", (int)A(c, 0), c->ret);
    s32_record_write();
    _exit((int)A(c, 0));
}
BRIDGE(b_abort)
{
    s32_leave_to_exit("abort()");
    uint32_t offset = 0;
    const char *caller = loader_symbol_for(c->ret, &offset);
    fflush(stdout);
    s32_error("guest called abort() from 0x%08x (%s+0x%x)", c->ret, caller ? caller : "?", offset);
    cpu_report_end("abort()");
    fflush(stderr);
    s32_guest_abort("abort()", c->ret);
}
BRIDGE(b_eprintf)
{
    s32_leave_to_exit("__eprintf");
    struct gva va = {c->sp + 8};
    struct s32_buffer text;
    s32_buffer_init(&text);
    s32_format(&text, AS(c, 0) ? AS(c, 0) : "", &va);
    fflush(stdout);
    fwrite(text.data, 1, text.length, stderr);
    fflush(stderr);
    s32_buffer_free(&text);
    cpu_report_end("__eprintf");
    s32_guest_abort("__eprintf", c->ret);
}
BRIDGE(b_assert_rtn)
{
    s32_leave_to_exit("assertion failure");
    fflush(stdout);
    fprintf(stderr, "Assertion failed: (%s), function %s, file %s, line %d.\n",
            AS(c, 3) ? AS(c, 3) : "?", AS(c, 0) ? AS(c, 0) : "?", AS(c, 1) ? AS(c, 1) : "?", (int)A(c, 2));
    cpu_report_end("assertion failure");
    s32_guest_abort("assertion failure", c->ret);
}

static void add_exit_handler(uint32_t function, uint32_t argument, int with_argument, uint32_t library)
{
    s32_lock_for_program(&exit_lock);
    if (exit_handler_count == exit_handler_room) {
        exit_handler_room = exit_handler_room ? exit_handler_room * 2 : 256;
        exit_handlers = realloc(exit_handlers, (size_t)exit_handler_room * sizeof(*exit_handlers));
    }
    exit_handlers[exit_handler_count++] = (struct exit_handler){function, argument, with_argument, library};
    s32_unlock(&exit_lock);
}

static void run_exit_handlers(uint32_t low, uint32_t high)
{
    s32_lock_for_program(&exit_lock);
    for (int k = exit_handler_count - 1; k >= 0; --k) {
        struct exit_handler h = exit_handlers[k];
        if (h.library < low || h.library >= high) continue;
        memmove(&exit_handlers[k], &exit_handlers[k + 1], (size_t)(--exit_handler_count - k) * sizeof(h));
        cpu_call(h.function, &h.argument, h.with_argument);
        k = exit_handler_count;
    }
    s32_unlock(&exit_lock);
}

void s32_add_exit_handler(uint32_t function, uint32_t argument, int with_argument)
{
    add_exit_handler(function, argument, with_argument, function);
}

BRIDGE(b_atexit) { add_exit_handler(A(c, 0), 0, 0, A(c, 0)); R32(c, 0); }
BRIDGE(b_cxa_atexit) { add_exit_handler(A(c, 0), A(c, 1), 1, A(c, 2) ? A(c, 2) : A(c, 0)); R32(c, 0); }
BRIDGE(b_cxa_finalize)
{
    struct gimage *image = A(c, 0) ? loader_image_at(A(c, 0)) : NULL;
    if (image) run_exit_handlers(image->low, image->high);
}

BRIDGE(b_stack_chk_fail)
{
    fflush(stdout);
    s32_error("guest stack smashing detected (return address 0x%08x)", c->ret);
    s32_record_crash("stack smashing detected", "?");
    _exit(134);
}

static void init_stack_guard(uint32_t address)
{
    uint32_t value = arc4random() & 0xffff00ffu;
    gw32(address, value);
}

BRIDGE(b_dyld_nop);

static void init_zero(uint32_t address)
{
    gw32(address, 0);
}

/* old start files call these two without a look at whether they are empty */
static void init_nothing(uint32_t address) { gw32(address, bridge_callback(b_dyld_nop, "nothing to set up")); }

static void init_argc(uint32_t address) { gw32(address, loader_process.argc); }
static void init_argv(uint32_t address) { gw32(address, loader_process.argv); }
static void init_environ(uint32_t address) { gw32(address, loader_process.envp); }
static void init_progname(uint32_t address) { gw32(address, gr32(loader_process.progname_cell)); }

static uint32_t task_self_cell, bootstrap_port_cell;

static void ports_after_fork(void)
{
    if (task_self_cell) gw32(task_self_cell, mach_task_self());
    if (bootstrap_port_cell) gw32(bootstrap_port_cell, bootstrap_port);
}

static void init_port(uint32_t *cell, uint32_t address)
{
    static int registered;
    if (!registered) pthread_atfork(NULL, NULL, ports_after_fork);
    registered = 1;
    *cell = address;
    ports_after_fork();
}

static void init_task_self(uint32_t address) { init_port(&task_self_cell, address); }
static void init_bootstrap_port(uint32_t address) { init_port(&bootstrap_port_cell, address); }

BRIDGE(b_error) { R32(c, guest_errno_address()); }

BRIDGE(b_dyld_stub_binding_helper)
{
    s32_fatal("lazy binding helper called from 0x%08x; every import should already be bound", c->ret);
}

BRIDGE(b_dyld_nop) { R32(c, 0); }
BRIDGE(b_dyld_mod_term_funcs_lookup) { R32(c, 0); }

/* A program in memory goes on where dyld would start it: with its arguments on the stack and nothing below them. */
BRIDGE(b_dyld_start)
{
    uint32_t entry = loader_start_in_memory(c->ret, c->sp + 4);
    if (!entry) s32_fatal("dyld was asked to start a program at 0x%08x, but there is none it can start", c->ret);
    c->ret = entry;
    gw32(c->sp, entry);
    R32(c, entry);
}

/* What dyld of Mac OS X 10.4 to 10.7 knows by name, and the function it stands for. Left out is what 10.4 only had to say
   that it is missing, and fast_stub_entry and dlord, which only some versions had. */
#define DYLD_(name) {"__dyld_" name, "__dyld_" name}
#define SAME(name) {"__dyld_" name, "_" name}
static const struct {
    const char *name, *function;
} dyld_functions[] = {
    SAME("dlopen"), SAME("dlsym"), SAME("dlclose"), SAME("dlerror"), SAME("dladdr"), SAME("dlopen_preflight"),
    DYLD_("image_count"), DYLD_("get_image_header"), DYLD_("get_image_vmaddr_slide"), DYLD_("get_image_slide"),
    DYLD_("get_image_name"), DYLD_("get_image_header_containing_address"), DYLD_("image_containing_address"),
    {"__dyld_image_path_containing_address", "_dyld_image_path_containing_address"}, DYLD_("get_all_image_infos"),
    SAME("_NSGetExecutablePath"), DYLD_("register_func_for_add_image"), DYLD_("register_func_for_remove_image"),
    SAME("dyld_register_image_state_change_handler"), DYLD_("find_unwind_sections"),
    DYLD_("make_delayed_module_initializer_calls"), DYLD_("call_module_initializers_for_dylib"), DYLD_("mod_term_funcs"),
    DYLD_("lookup_and_bind"), DYLD_("lookup_and_bind_with_hint"), DYLD_("lookup_and_bind_fully"),
    DYLD_("bind_fully_image_containing_address"), DYLD_("bind_objc_module"), DYLD_("link_module"),
    {"__dyld_unlink_module", "_NSUnLinkModule"}, {"__dyld_install_handlers", "_NSInstallLinkEditErrorHandlers"},
    {"__dyld_link_edit_error", "_NSLinkEditError"}, DYLD_("install_link_edit_symbol_handlers"),
    DYLD_("register_binding_handler"), DYLD_("register_thread_helpers"), DYLD_("moninit"), DYLD_("launched_prebound"),
    DYLD_("all_twolevel_modules_prebound"), DYLD_("update_prebinding"), DYLD_("shared_cache_some_image_overridden"),
    DYLD_("fork_prepare"), DYLD_("fork_parent"), DYLD_("fork_child"), DYLD_("fork_child_final"),
    SAME("NSAddImage"), SAME("NSAddLibrary"), SAME("NSAddLibraryWithSearching"), SAME("NSAddressOfSymbol"),
    SAME("NSCreateObjectFileImageFromFile"), SAME("NSCreateObjectFileImageFromMemory"), SAME("NSDestroyObjectFileImage"),
    SAME("NSFindSectionAndOffsetInObjectFileImage"), SAME("NSGetSectionDataInObjectFileImage"),
    SAME("NSHasModInitObjectFileImage"), SAME("NSIsSymbolDefinedInObjectFileImage"), SAME("NSIsSymbolNameDefined"),
    SAME("NSIsSymbolNameDefinedInImage"), SAME("NSIsSymbolNameDefinedWithHint"), SAME("NSLibraryNameForModule"),
    SAME("NSLinkModule"), SAME("NSLookupAndBindSymbol"), SAME("NSLookupAndBindSymbolWithHint"), SAME("NSLookupSymbolInImage"),
    SAME("NSLookupSymbolInModule"), SAME("NSMakePrivateModulePublic"), SAME("NSModuleForSymbol"), SAME("NSNameOfModule"),
    SAME("NSNameOfSymbol"), SAME("NSSymbolDefinitionCountInObjectFileImage"), SAME("NSSymbolDefinitionNameInObjectFileImage"),
    SAME("NSSymbolReferenceCountInObjectFileImage"), SAME("NSSymbolReferenceNameInObjectFileImage"),
};
#undef DYLD_
#undef SAME
enum { DYLD_FUNCTION_COUNT = sizeof(dyld_functions) / sizeof(dyld_functions[0]) };

uint32_t s32_dyld_function(unsigned index)
{
    return index < DYLD_FUNCTION_COUNT ? bridge_lookup(dyld_functions[index].function) : 0;
}

BRIDGE(b_dyld_func_lookup)
{
    const char *name = AS(c, 0);
    unsigned k = 0;
    while (k < DYLD_FUNCTION_COUNT && name && strcmp(dyld_functions[k].name, name)) ++k;
    const int found = name && k < DYLD_FUNCTION_COUNT;
    if (A(c, 1)) gw32(A(c, 1), found ? loader_dyld_function(k) : 0);
    if (!found) s32_note("the program asks the dynamic linker for %s, which is not there", name ? name : "?");
    R32(c, (uint32_t)found);
}

BRIDGE(b_dyld_image_count) { R32(c, loader_image_count()); }
BRIDGE(b_dyld_present) { R32(c, 1); }
BRIDGE(b_dyld_get_image_header)
{
    struct gimage *image = loader_image_index(A(c, 0));
    R32(c, image ? image->header : 0);
}
static uint32_t find_segment(uint32_t header, const char *segname)
{
    if (gmem_page_prot(header) < 0 || gr32(header) != 0xfeedfaceu) return 0;
    uint32_t ncmds = gr32(header + 16), at = header + 28;
    for (uint32_t k = 0; k < ncmds; ++k) {
        uint32_t cmd = gr32(at), size = gr32(at + 4);
        if (cmd == 1 && !strncmp(gp(at + 8), segname, 16)) return at;
        if (size < 8) break;
        at += size;
    }
    return 0;
}

static uint32_t find_section(uint32_t header, const char *segname, const char *sectname)
{
    uint32_t segment = find_segment(header, segname);
    if (!segment) return 0;
    uint32_t nsects = gr32(segment + 48), section = segment + 56;
    for (uint32_t n = 0; n < nsects; ++n, section += 68) {
        if (!strncmp(gp(section), sectname, 16)) return section;
    }
    return 0;
}

static uint32_t image_slide(uint32_t header)
{
    uint32_t text = find_segment(header, "__TEXT");
    return text ? header - gr32(text + 24) : 0;
}

static void section_data(struct gcall *c, uint32_t header, uint32_t segname, uint32_t sectname, uint32_t size_out,
                         int slid)
{
    uint32_t section = segname && sectname ? find_section(header, gp(segname), gp(sectname)) : 0;
    if (size_out) gw32(size_out, section ? gr32(section + 36) : 0);
    R32(c, section ? gr32(section + 32) + (slid ? image_slide(header) : 0) : 0);
}

static uint32_t main_header(void) { return loader_main ? loader_main->header : 0; }

BRIDGE(b_getsectdata) { section_data(c, main_header(), A(c, 0), A(c, 1), A(c, 2), 0); }
BRIDGE(b_getsectdatafromheader) { section_data(c, A(c, 0), A(c, 1), A(c, 2), A(c, 3), 0); }
BRIDGE(b_getsectiondata) { section_data(c, A(c, 0), A(c, 1), A(c, 2), A(c, 3), 1); }
BRIDGE(b_getsegmentdata)
{
    const uint32_t segment = A(c, 0) && A(c, 1) ? find_segment(A(c, 0), AS(c, 1)) : 0;
    if (A(c, 2)) gw32(A(c, 2), segment ? gr32(segment + 28) : 0);
    R32(c, segment ? gr32(segment + 24) + image_slide(A(c, 0)) : 0);
}
BRIDGE(b_getsegbyname) { R32(c, A(c, 0) ? find_segment(main_header(), AS(c, 0)) : 0); }

BRIDGE(b_getsectbyname)
{
    R32(c, A(c, 0) && A(c, 1) ? find_section(main_header(), AS(c, 0), AS(c, 1)) : 0);
}

BRIDGE(b_getsectbynamefromheader)
{
    R32(c, A(c, 1) && A(c, 2) ? find_section(A(c, 0), AS(c, 1), AS(c, 2)) : 0);
}

BRIDGE(b_dyld_get_image_vmaddr_slide)
{
    struct gimage *image = loader_image_index(A(c, 0));
    R32(c, image ? image->slide : 0);
}

BRIDGE(b_dyld_get_image_slide)
{
    struct gimage *image = loader_image_at(A(c, 0));
    R32(c, image && image->header == A(c, 0) ? image->slide : 0);
}

uint32_t s32_guest_image_name(struct gimage *image)
{
    if (!image) return 0;
    if (!image->guest_path) {
        char path[PATH_MAX];
        strlcpy(path, image->path, sizeof(path));
        s32_show_folder(path, sizeof(path));
        image->guest_path = gstrdup(path);
    }
    return image->guest_path;
}

/* dyld takes a name for one of a loaded library when it leads to the same file, by a link too. */
struct gimage *s32_loaded_image(const char *path)
{
    struct stat st;
    for (struct gimage *k = loader_images; k; k = k->next)
        if ((k->path && !strcmp(k->path, path)) || (k->install_name && !strcmp(k->install_name, path)) ||
            (k->guest_path && !strcmp(gp(k->guest_path), path)))
            return k;
    if (stat(path, &st)) return NULL;
    for (struct gimage *k = loader_images; k; k = k->next)
        if (k->inode && k->inode == st.st_ino && k->device == st.st_dev) return k;
    return NULL;
}

BRIDGE(b_dyld_get_image_name) { R32(c, s32_guest_image_name(loader_image_index(A(c, 0)))); }

BRIDGE(b_dyld_image_path_containing_address) { R32(c, s32_guest_image_name(loader_image_at(A(c, 0)))); }

static uint32_t add_image_callbacks[64];
static int add_image_callback_count;

enum { IMAGES_INITIALIZED = 50, IMAGES_TERMINATED = 60 };
static struct {
    uint32_t state, handler;
} state_handlers[16];
static int state_handler_count;

static void notify_state(struct gimage *image, int gone)
{
    if (!state_handler_count) return;
    uint32_t info = gcalloc(3, 4);
    gw32(info, image->header);
    gw32(info + 4, s32_guest_image_name(image));
    for (int k = 0; k < state_handler_count; ++k) {
        if ((state_handlers[k].state == IMAGES_TERMINATED) != gone) continue;
        cpu_call(state_handlers[k].handler, (const uint32_t[]){state_handlers[k].state, 1, info}, 3);
    }
    gfree(info);
}

void bridge_notify_image_added(struct gimage *image)
{
    for (int k = 0; k < add_image_callback_count; ++k) {
        const uint32_t args[] = {image->header, image->slide};
        cpu_call(add_image_callbacks[k], args, 2);
    }
    notify_state(image, 0);
}

static uint32_t remove_image_callbacks[64];
static int remove_image_callback_count;

static void image_closing(struct gimage *image)
{
    if (image->initialized) run_exit_handlers(image->low, image->high);
    for (int k = 0; k < remove_image_callback_count; ++k) {
        const uint32_t args[] = {image->header, image->slide};
        cpu_call(remove_image_callbacks[k], args, 2);
    }
    notify_state(image, 1);
}

BRIDGE(b_dyld_register_func_for_remove_image)
{
    if (remove_image_callback_count < 64) remove_image_callbacks[remove_image_callback_count++] = A(c, 0);
}

BRIDGE(b_dyld_register_func_for_add_image)
{
    if (add_image_callback_count < 64) add_image_callbacks[add_image_callback_count++] = A(c, 0);
    for (struct gimage *image = loader_images; image; image = image->next) {
        const uint32_t args[] = {image->header, image->slide};
        cpu_call(A(c, 0), args, 2);
    }
}

BRIDGE(b_NSGetExecutablePath)
{
    const char *path = loader_process.executable_path ? loader_process.executable_path : "";
    uint32_t size = gr32(A(c, 1));
    uint32_t needed = (uint32_t)strlen(path) + 1;
    if (size < needed) {
        gw32(A(c, 1), needed);
        R32(c, (uint32_t)-1);
        return;
    }
    memcpy(AP(c, 0), path, needed);
    R32(c, 0);
}
BRIDGE(b_NSGetArgc) { R32(c, loader_process.argc_cell); }
BRIDGE(b_NSGetArgv) { R32(c, loader_process.argv_cell); }
BRIDGE(b_NSGetEnviron) { R32(c, loader_process.environ_cell); }
BRIDGE(b_NSGetProgname) { R32(c, loader_process.progname_cell); }
BRIDGE(b_NSGetMachExecuteHeader) { R32(c, loader_main ? loader_main->header : 0); }


uint32_t s32_dyld_all_image_infos(void)
{
    static uint32_t infos, array;
    static unsigned array_changes;
    loader_lock();
    if (!infos) infos = gcalloc(1, 0x100);
    unsigned count = loader_image_count();
    if (!array || loader_changes != array_changes) {
        if (array) gfree(array);
        array = gcalloc(count ? count : 1, 12);
        for (unsigned k = 0; k < count; ++k) {
            struct gimage *image = loader_image_index(k);
            gw32(array + 12 * k, image->header);
            gw32(array + 12 * k + 4, s32_guest_image_name(image));
        }
        array_changes = loader_changes;
    }
    gw32(infos, 1);
    gw32(infos + 4, count);
    gw32(infos + 8, array);
    gw8(infos + 0x11, 1);
    gw32(infos + 0x14, loader_dyld_image());
    loader_unlock();
    return infos;
}

BRIDGE(b_dyld_get_all_image_infos) { R32(c, s32_dyld_all_image_infos()); }

/* (state, whether all images in one call, handler). The images that are there have all been initialized. */
BRIDGE(b_dyld_register_image_state_change_handler)
{
    const uint32_t state = A(c, 0), handler = A(c, 2);
    const int batch = (uint8_t)A(c, 1) != 0;
    if (!handler || state_handler_count == 16) return;
    state_handlers[state_handler_count].state = state;
    state_handlers[state_handler_count++].handler = handler;
    const uint32_t infos = s32_dyld_all_image_infos(), count = gr32(infos + 4), array = gr32(infos + 8);
    if (batch && state <= IMAGES_INITIALIZED) cpu_call(handler, (const uint32_t[]){state, count, array}, 3);
    for (uint32_t k = 0; !batch && state == IMAGES_INITIALIZED && k < count; ++k)
        cpu_call(handler, (const uint32_t[]){state, 1, array + 12 * k}, 3);
}

BRIDGE(b_dyld_moninit)
{
    for (struct gimage *image = loader_images; image && A(c, 0); image = image->next) {
        const struct gsection *text = loader_section(image, "__TEXT", "__text");
        if (text) cpu_call(A(c, 0), (const uint32_t[]){text->addr, text->addr + text->size}, 2);
    }
}

static uint32_t lookup_any(const char *name, uint32_t *module)
{
    uint32_t address = loader_lookup_global(name);
    struct gimage *image = address ? loader_image_at(address) : NULL;
    if (!address) address = bridge_lookup(name);
    if (module) *module = image ? image->header : address ? 1 : 0;
    return address;
}

static void lookup_and_bind(struct gcall *c, const char *name, uint32_t address_out, uint32_t module_out)
{
    uint32_t module = 0;
    uint32_t address = name ? lookup_any(name, &module) : 0;
    if (!address) s32_debug("dyld: lookup_and_bind found no %s", name ? name : "?");
    if (address_out) gw32(address_out, address);
    if (module_out) gw32(module_out, module);
    R32(c, 0);
}

BRIDGE(b_dyld_lookup_and_bind) { lookup_and_bind(c, AS(c, 0), A(c, 1), A(c, 2)); }
BRIDGE(b_dyld_lookup_and_bind_with_hint) { lookup_and_bind(c, AS(c, 0), A(c, 2), A(c, 3)); }
BRIDGE(b_dyld_image_containing_address) { R32(c, loader_image_at(A(c, 0)) != NULL); }
BRIDGE(b_dyld_get_image_header_containing_address)
{
    struct gimage *image = loader_image_at(A(c, 0));
    R32(c, image ? image->header : 0);
}

struct object_file_image {
    void *bytes;
    size_t size;
    char *path; /* NULL for one from memory, which is at given */
    uint32_t given, given_size, guest, handle;
    struct object_file_image *next;
};
static struct object_file_image *object_files;

static uint32_t new_object_file(void *bytes, size_t size, const char *path, uint32_t given, uint32_t given_size)
{
    struct object_file_image *file = calloc(1, sizeof(*file));
    *file = (struct object_file_image){bytes, size, path ? strdup(path) : NULL, given, given_size, 0, gcalloc(1, 4), NULL};
    loader_lock();
    file->next = object_files;
    object_files = file;
    loader_unlock();
    return file->handle;
}

static struct object_file_image *object_file(uint32_t handle)
{
    loader_lock();
    struct object_file_image *file = object_files;
    while (file && file->handle != handle) file = file->next;
    loader_unlock();
    return file;
}

static int object_file_ok(const void *bytes, size_t size)
{
    const uint8_t *p = bytes;
    uint32_t magic = 0;
    if (size < sizeof(magic)) return 0;
    memcpy(&magic, p, sizeof(magic));
    if (magic == FAT_CIGAM || magic == FAT_MAGIC) {
        uint32_t count = 0;
        if (size < 8) return 0;
        memcpy(&count, p + 4, 4);
        if (magic == FAT_CIGAM) count = OSSwapInt32(count);
        size_t offset = 0;
        for (uint32_t k = 0; k < count && 8 + 20 * (size_t)(k + 1) <= size && !offset; ++k) {
            uint32_t arch[5];
            memcpy(arch, p + 8 + 20 * k, sizeof(arch));
            if (magic == FAT_CIGAM)
                for (int i = 0; i < 5; ++i) arch[i] = OSSwapInt32(arch[i]);
            if (arch[0] == CPU_TYPE_I386) offset = arch[2];
        }
        if (!offset) return 0;
        if (offset > size || size - offset < 16) return 0;
        p += offset;
        size -= offset;
        memcpy(&magic, p, sizeof(magic));
    }
    if (magic != MH_MAGIC || size < 16) return 0;
    uint32_t machine;
    memcpy(&machine, p + 4, 4);
    if (machine != CPU_TYPE_I386) return 0;
    uint32_t filetype;
    memcpy(&filetype, p + 12, 4);
    return filetype == MH_BUNDLE ? 1 : 2;
}

/* dyld goes by the segments and not by the size it is told, and Quake 4 tells it too little */
static uint32_t memory_image_size(uint32_t address, uint32_t size)
{
    uint32_t at = address + 28, whole = size;
    if (!gmem_is_mapped(address, 28) || gr32(address) != MH_MAGIC || !gmem_is_mapped(at, gr32(address + 20))) return size;
    uint32_t end = at + gr32(address + 20);
    for (uint32_t k = 0; k < gr32(address + 16) && at + 8 <= end && gr32(at + 4) >= 8; ++k, at += gr32(at + 4))
        if (gr32(at) == LC_SEGMENT && at + 56 <= end && gr32(at + 32) + gr32(at + 36) > whole) whole = gr32(at + 32) + gr32(at + 36);
    return whole > size && gmem_is_mapped(address, whole) ? whole : size;
}

BRIDGE(b_ns_create_object_file_image_from_memory)
{
    uint32_t address = A(c, 0), size = memory_image_size(address, A(c, 1));
    int result = address && size ? object_file_ok(g2h(address), size) : 0;
    if (result == 1) {
        void *copy = malloc(size);
        memcpy(copy, g2h(address), size);
        uint32_t handle = new_object_file(copy, size, NULL, address, A(c, 1));
        if (A(c, 2)) gw32(A(c, 2), handle);
    }
    R32(c, (uint32_t)result);
}

BRIDGE(b_ns_create_object_file_image_from_file)
{
    const char *path = AS(c, 0);
    int fd = path ? open(path, O_RDONLY) : -1;
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size <= 0) {
        if (fd >= 0) close(fd);
        R32(c, 2);
        return;
    }
    void *bytes = malloc((size_t)st.st_size);
    ssize_t got = read(fd, bytes, (size_t)st.st_size);
    close(fd);
    int result = got == st.st_size && object_file_ok(bytes, (size_t)st.st_size) == 1 ? 1 : 2;
    if (result == 1) {
        uint32_t handle = new_object_file(bytes, (size_t)st.st_size, path, 0, 0);
        if (A(c, 1)) gw32(A(c, 1), handle);
    } else {
        free(bytes);
    }
    R32(c, (uint32_t)result);
}

BRIDGE(b_ns_destroy_object_file_image)
{
    loader_lock();
    struct object_file_image **link = &object_files;
    while (*link && (*link)->handle != A(c, 0)) link = &(*link)->next;
    struct object_file_image *file = *link;
    if (file) *link = file->next;
    loader_unlock();
    R32(c, file ? 1 : 0);
    if (!file) return;
    if (file->guest) gfree(file->guest);
    if (gmalloc_size(file->given)) gfree(file->given);
    else if (file->given) gmem_unmap(file->given & ~(uint32_t)(GMEM_PAGE - 1), file->given_size + (file->given & (GMEM_PAGE - 1)));
    gfree(file->handle);
    free(file->bytes);
    free(file->path);
    free(file);
}

/* the i386 part of the file, where the program can read it */
static uint32_t object_file_guest(struct object_file_image *file)
{
    if (!file || file->guest) return file ? file->guest : 0;
    const uint8_t *p = file->bytes;
    const struct fat_header *fat = file->bytes;
    const struct fat_arch *arch = (const void *)(fat + 1);
    size_t at = 0, size = file->size;
    for (uint32_t k = 0; fat->magic == FAT_CIGAM && k < OSSwapInt32(fat->nfat_arch); ++k) {
        if (OSSwapInt32(arch[k].cputype) != CPU_TYPE_I386) continue;
        at = OSSwapInt32(arch[k].offset);
        size = file->size - at < OSSwapInt32(arch[k].size) ? file->size - at : OSSwapInt32(arch[k].size);
    }
    file->guest = gmalloc(size);
    memcpy(g2h(file->guest), p + at, size);
    return file->guest;
}

static uint32_t find_command(uint32_t header, uint32_t kind)
{
    uint32_t at = header + 28;
    for (uint32_t k = 0; header && k < gr32(header + 16); ++k, at += gr32(at + 4))
        if (gr32(at) == kind) return at;
    return 0;
}

/* the external symbols that the file defines, or those it only refers to */
static uint32_t object_file_symbol(uint32_t image, int defined, uint32_t ordinal, uint32_t *count, int *tentative)
{
    uint32_t header = object_file_guest(object_file(image)), symtab = find_command(header, 2), found = 0;
    *count = 0;
    for (uint32_t k = 0; symtab && k < gr32(symtab + 12); ++k) {
        uint32_t s = header + gr32(symtab + 8) + 12 * k;
        uint8_t type = gr8(s + 4);
        if (type & N_STAB || !(type & N_EXT) || ((type & N_TYPE) != N_UNDF) != defined) continue;
        if ((*count)++ != ordinal) continue;
        found = header + gr32(symtab + 16) + gr32(s);
        if (tentative) *tentative = gr32(s + 8) != 0;
    }
    return found;
}

static void symbol_count(struct gcall *c, int defined)
{
    uint32_t count;
    object_file_symbol(A(c, 0), defined, UINT32_MAX, &count, NULL);
    R32(c, count);
}

BRIDGE(b_ns_symbol_definition_count) { symbol_count(c, 1); }
BRIDGE(b_ns_symbol_reference_count) { symbol_count(c, 0); }

BRIDGE(b_ns_symbol_definition_name)
{
    uint32_t count;
    R32(c, object_file_symbol(A(c, 0), 1, A(c, 1), &count, NULL));
}

BRIDGE(b_ns_symbol_reference_name)
{
    uint32_t count;
    int tentative = 0;
    uint32_t name = object_file_symbol(A(c, 0), 0, A(c, 1), &count, &tentative);
    if (name && A(c, 2)) gw8(A(c, 2), (uint8_t)tentative);
    R32(c, name);
}

BRIDGE(b_ns_is_symbol_defined_in_object_file)
{
    uint32_t count = 1, name, found = 0;
    for (uint32_t k = 0; AS(c, 1) && !found && k < count; ++k) {
        name = object_file_symbol(A(c, 0), 1, k, &count, NULL);
        found = name && !strcmp(g2h(name), AS(c, 1));
    }
    R32(c, found);
}

BRIDGE(b_ns_get_section_data)
{
    uint32_t header = object_file_guest(object_file(A(c, 0)));
    uint32_t section = header && AS(c, 1) && AS(c, 2) ? find_section(header, AS(c, 1), AS(c, 2)) : 0;
    if (section && A(c, 3)) gw32(A(c, 3), gr32(section + 36));
    R32(c, section ? header + gr32(section + 40) : 0);
}

/* (image, offset in it, segment's name, section's name, offset in the section) */
BRIDGE(b_ns_find_section_and_offset)
{
    uint32_t header = object_file_guest(object_file(A(c, 0))), base = 0, at = header + 28;
    int found = 0, first = 1;
    for (uint32_t k = 0; header && !found && k < gr32(header + 16); ++k, at += gr32(at + 4)) {
        if (gr32(at) != LC_SEGMENT) continue;
        if (first) base = gr32(at + 24);
        first = 0;
        for (uint32_t n = 0, section = at + 56; !found && n < gr32(at + 48); ++n, section += 68) {
            uint32_t offset = base + A(c, 1) - gr32(section + 32);
            if (offset >= gr32(section + 36)) continue;
            found = 1;
            if (A(c, 2)) gw32(A(c, 2), section + 16);
            if (A(c, 3)) gw32(A(c, 3), section);
            if (A(c, 4)) gw32(A(c, 4), offset);
        }
    }
    R32(c, (uint32_t)found);
}

BRIDGE(b_ns_has_mod_init)
{
    uint32_t header = object_file_guest(object_file(A(c, 0))), at = header + 28;
    int found = find_command(header, LC_ROUTINES) != 0;
    for (uint32_t k = 0; header && !found && k < gr32(header + 16); ++k, at += gr32(at + 4))
        for (uint32_t n = 0; gr32(at) == LC_SEGMENT && n < gr32(at + 48); ++n)
            found |= (gr32(at + 56 + 68 * n + 56) & SECTION_TYPE) == S_MOD_INIT_FUNC_POINTERS;
    R32(c, (uint32_t)found);
}

static void link_module(struct gcall *c, const char *path, const void *bytes, size_t size, uint32_t options)
{
    loader_lock();
    struct gimage *requester = loader_image_at(c->ret);
    struct gimage *image = loader_load_memory(path, bytes, size, requester ? requester : loader_main);
    if (image) {
        if (!(options & NSLINKMODULE_OPTION_DONT_CALL_MOD_INIT_ROUTINES)) loader_run_initializers(image);
        bridge_notify_image_added(image);
    }
    loader_unlock();
    R32(c, image ? image->header : 0);
}

BRIDGE(b_ns_link_module)
{
    struct object_file_image *file = object_file(A(c, 0));
    const char *name = AS(c, 1);
    R32(c, 0);
    if (file) link_module(c, file->path ? file->path : name && *name ? name : "memory image", file->bytes, file->size, A(c, 2));
}

/* (bytes, size, name, options), with the file's path behind the name if an option says so */
BRIDGE(b_dyld_link_module)
{
    const char *name = AS(c, 2);
    uint32_t size = memory_image_size(A(c, 0), A(c, 1));
    if (name && A(c, 3) & NSLINKMODULE_OPTION_TRAILING_PHYS_NAME) name += strlen(name) + 1;
    R32(c, 0);
    if (!size || !object_file_ok(AP(c, 0), size)) return;
    link_module(c, name && *name ? name : "memory image", AP(c, 0), size, A(c, 3));
}

uint32_t s32_bridged_library_name(uint32_t address);

static struct gimage *module_image(uint32_t module)
{
    for (struct gimage *image = loader_images; image; image = image->next) {
        if (image->header == module) return image;
    }
    return NULL;
}

BRIDGE(b_ns_unlink_module)
{
    loader_lock();
    struct gimage *image = A(c, 0) ? module_image(A(c, 0)) : NULL;
    if (image && image->opened) {
        image->opened = 1;
        image->stays = (A(c, 1) & NSUNLINKMODULE_OPTION_KEEP_MEMORY_MAPPED) != 0;
        loader_dlclose(image);
    }
    loader_unlock();
    R32(c, image != NULL || s32_bridged_library_name(A(c, 0)));
}

/* An NSSymbol is an entry of a symbol table. The loader of Aspyr's Quake 4 reads the address out of it. */
enum { SYMBOL_SIZE = 16, SYMBOLS_IN_BLOCK = 256 };
static uint32_t *symbol_blocks;
static uint32_t symbol_count_all, *symbol_places, symbol_place_count;
static pthread_mutex_t symbols_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t symbol_at(uint32_t n) { return symbol_blocks[n / SYMBOLS_IN_BLOCK] + n % SYMBOLS_IN_BLOCK * SYMBOL_SIZE; }

static uint32_t *symbol_place(uint32_t address)
{
    uint32_t k = address * 2654435761u & (symbol_place_count - 1);
    while (symbol_places[k] && gr32(symbol_at(symbol_places[k] - 1) + 12) != address) k = (k + 1) & (symbol_place_count - 1);
    return symbol_places + k;
}

static uint32_t symbol_for(uint32_t address)
{
    if (!address) return 0;
    pthread_mutex_lock(&symbols_lock);
    if (symbol_count_all * 2 >= symbol_place_count) {
        symbol_place_count = symbol_place_count ? symbol_place_count * 2 : 512;
        free(symbol_places);
        symbol_places = calloc(symbol_place_count, sizeof(*symbol_places));
        for (uint32_t k = 0; k < symbol_count_all; ++k) *symbol_place(gr32(symbol_at(k) + 12)) = k + 1;
    }
    uint32_t *place = symbol_place(address);
    if (!*place) {
        if (symbol_count_all % SYMBOLS_IN_BLOCK == 0) {
            uint32_t blocks = symbol_count_all / SYMBOLS_IN_BLOCK;
            symbol_blocks = realloc(symbol_blocks, (blocks + 1) * sizeof(*symbol_blocks));
            symbol_blocks[blocks] = gcalloc(SYMBOLS_IN_BLOCK, SYMBOL_SIZE);
        }
        struct gimage *image = loader_image_at(address);
        uint32_t entry = symbol_at(symbol_count_all);
        gw8(entry + 4, N_SECT | N_EXT);
        gw8(entry + 5, 1);
        gw32(entry + 8, address - (image ? image_slide(image->header) : 0));
        gw32(entry + 12, address);
        *place = ++symbol_count_all;
    }
    uint32_t symbol = symbol_at(*place - 1);
    pthread_mutex_unlock(&symbols_lock);
    return symbol;
}

static uint32_t symbol_address(uint32_t symbol)
{
    pthread_mutex_lock(&symbols_lock);
    for (uint32_t k = 0; k * SYMBOLS_IN_BLOCK < symbol_count_all; ++k)
        if (symbol - symbol_blocks[k] < SYMBOLS_IN_BLOCK * SYMBOL_SIZE) {
            symbol = gr32(symbol + 12);
            break;
        }
    pthread_mutex_unlock(&symbols_lock);
    return symbol;
}

BRIDGE(b_ns_lookup_symbol_in_module)
{
    struct gimage *image = module_image(A(c, 0));
    const char *name = AS(c, 1);
    R32(c, symbol_for(!name ? 0 : image ? loader_lookup(image, name) : s32_bridged_library_name(A(c, 0)) ? bridge_lookup(name) : 0));
}

BRIDGE(b_ns_address_of_symbol) { R32(c, symbol_address(A(c, 0))); }
BRIDGE(b_ns_is_symbol_name_defined) { R32(c, AS(c, 0) && lookup_any(AS(c, 0), NULL) ? 1 : 0); }
BRIDGE(b_ns_lookup_and_bind_symbol) { R32(c, AS(c, 0) ? symbol_for(lookup_any(AS(c, 0), NULL)) : 0); }

uint32_t s32_static_string(const char *text)
{
    static struct {
        const char *host;
        uint32_t guest;
    } cache[256];
    static unsigned used;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    if (!text) return 0;
    pthread_mutex_lock(&lock);
    uint32_t found = 0;
    for (unsigned k = 0; k < used && !found; ++k) {
        if (cache[k].host == text) found = cache[k].guest;
    }
    if (found && strcmp((const char *)g2h(found), text)) found = 0;
    if (!found) {
        found = gstrdup(text);
        if (used < 256) {
            cache[used].host = text;
            cache[used++].guest = found;
        }
    }
    pthread_mutex_unlock(&lock);
    return found;
}

struct host_image {
    char *path;
    uint32_t header;
};
static struct host_image host_images[64];
static int host_image_count;

void s32_host_framework_preload(const char *path)
{
    if (strncmp(path, "/System/Library/", 16) || s32_is_java(path) || dlopen(path, RTLD_LAZY | RTLD_GLOBAL | RTLD_NOLOAD)) return;
    if (dlopen(path, RTLD_LAZY | RTLD_GLOBAL) && s32_host) s32_host->frameworks_loaded();
}

static uint32_t host_image_header(const char *path)
{
    for (int k = 0; k < host_image_count; ++k) {
        if (!strcmp(host_images[k].path, path)) return host_images[k].header;
    }
    if (host_image_count == 64 || (strncmp(path, "/System/", 8) && strncmp(path, "/usr/lib/", 9)) ||
        !dlopen(path, RTLD_LAZY | RTLD_GLOBAL)) {
        return 0;
    }
    uint32_t header = gcalloc(1, 28);
    gw32(header, MH_MAGIC);
    gw32(header + 4, CPU_TYPE_I386);
    gw32(header + 8, CPU_SUBTYPE_I386_ALL);
    gw32(header + 12, MH_DYLIB);
    host_images[host_image_count++] = (struct host_image){strdup(path), header};
    if (s32_host) s32_host->frameworks_loaded();
    return header;
}

static int is_host_image(uint32_t header)
{
    for (int k = 0; k < host_image_count; ++k) {
        if (host_images[k].header == header) return 1;
    }
    return 0;
}

static uint32_t add_image(struct gcall *c, const char *path, uint32_t options, struct gimage **found)
{
    struct gimage *image = s32_loaded_image(path);
    if (!image && !(options & NSADDIMAGE_OPTION_RETURN_ONLY_IF_LOADED)) {
        struct gimage *requester = loader_image_at(c->ret);
        int created = 0;
        image = loader_dlopen(path, requester ? requester : loader_main, &created);
        if (image) image->permanent = 1;
        if (image && created) {
            loader_run_initializers(image);
            bridge_notify_image_added(image);
        }
    }
    *found = image;
    if (image) return image->header;
    if (options & NSADDIMAGE_OPTION_RETURN_ONLY_IF_LOADED) {
        int linked = 0;
        for (struct gimage *candidate = loader_images; candidate && !linked; candidate = candidate->next) {
            for (unsigned k = 0; k < candidate->ndeps && !linked; ++k) {
                linked = candidate->deps[k].name && !strcmp(candidate->deps[k].name, path);
            }
        }
        if (!linked) return 0;
    }
    return host_image_header(path);
}

static void add_library(struct gcall *c)
{
    struct gimage *image;
    loader_lock();
    R32(c, AS(c, 0) && add_image(c, AS(c, 0), NSADDIMAGE_OPTION_RETURN_ON_ERROR, &image) != 0);
    loader_unlock();
}

BRIDGE(b_ns_add_library) { add_library(c); }
BRIDGE(b_ns_install_link_edit_error_handlers) { (void)c; }

/* "System" names libSystem.B.dylib, and "Carbon" the framework */
static int library_named(const char *path, const char *name)
{
    if (!path) return 0;
    const char *leaf = strrchr(path, '/');
    leaf = leaf ? leaf + 1 : path;
    size_t length = strlen(name);
    return !strcmp(leaf, name) || (!strncmp(leaf, "lib", 3) && !strncmp(leaf + 3, name, length) && leaf[3 + length] == '.');
}

uint32_t s32_linked_version(const struct gimage *image, const char *name)
{
    uint32_t at = image->header + 28;
    for (uint32_t k = 0; k < gr32(image->header + 16); ++k, at += gr32(at + 4)) {
        uint32_t kind = gr32(at) & ~LC_REQ_DYLD;
        if ((kind == LC_LOAD_DYLIB || kind == (LC_LOAD_WEAK_DYLIB & ~LC_REQ_DYLD) || kind == (LC_REEXPORT_DYLIB & ~LC_REQ_DYLD)) &&
            library_named(g2h(at + gr32(at + 8)), name))
            return gr32(at + 16);
    }
    return UINT32_MAX;
}

BRIDGE(b_ns_version_of_link_time_library) { R32(c, loader_main && AS(c, 0) ? s32_linked_version(loader_main, AS(c, 0)) : UINT32_MAX); }

BRIDGE(b_ns_version_of_run_time_library)
{
    const char *name = AS(c, 0) ? AS(c, 0) : "";
    uint32_t version = UINT32_MAX;
    for (struct gimage *image = loader_images; image; image = image->next) {
        uint32_t id = find_command(image->header, LC_ID_DYLIB), linked = s32_linked_version(image, name);
        if (id && (library_named(image->path, name) || library_named(image->install_name, name))) {
            R32(c, gr32(id + 16));
            return;
        }
        if (linked != UINT32_MAX && (version == UINT32_MAX || linked > version)) version = linked;
    }
    double corefoundation, foundation, appkit;
    s32_framework_versions(&corefoundation, &foundation, &appkit);
    double known = library_named("CoreFoundation", name) ? corefoundation
                   : library_named("Foundation", name)   ? foundation
                   : library_named("AppKit", name)       ? appkit
                                                         : 0;
    if (known) version = (uint32_t)known << 16 | (uint32_t)((known - (uint32_t)known) * 100 + 0.5) << 8;
    else if (library_named("libSystem.B.dylib", name)) version = 125 << 16 | 2 << 8 | 11;
    else if (version == UINT32_MAX) version = (uint32_t)NSVersionOfRunTimeLibrary(name);
    R32(c, version);
}

BRIDGE(b_getsectdatafromFramework)
{
    struct gimage *found = NULL;
    for (struct gimage *image = loader_images; image && !found; image = image->next)
        if (image->path && strstr(image->path, ".framework/") && AS(c, 0) && library_named(image->path, AS(c, 0))) found = image;
    section_data(c, found ? found->header : 0, A(c, 1), A(c, 2), A(c, 3), 1);
}

BRIDGE(b_ns_name_of_symbol)
{
    uint32_t address = symbol_address(A(c, 0)), offset = 0;
    const char *name = loader_symbol_for(address, &offset);
    if (!name && address >= STUB_BASE && address < STUB_END) name = bridge_name((address - STUB_BASE) / STUB_SIZE);
    R32(c, name ? s32_static_string(name) : 0);
}

enum { LINK_ERROR_FILE = 1024, LINK_ERROR_TEXT = 256 };
static __thread uint32_t link_error;

static uint32_t link_error_cell(void)
{
    if (!link_error) link_error = gcalloc(1, 8 + LINK_ERROR_FILE + LINK_ERROR_TEXT);
    return link_error;
}

static void set_link_error(uint32_t kind, uint32_t number, const char *file, const char *text)
{
    uint32_t cell = link_error_cell();
    gw32(cell, kind);
    gw32(cell + 4, number);
    snprintf(g2h(cell + 8), LINK_ERROR_FILE, "%s", file);
    snprintf(g2h(cell + 8 + LINK_ERROR_FILE), LINK_ERROR_TEXT, "%s", text);
}

BRIDGE(b_ns_add_image)
{
    const char *path = AS(c, 0);
    uint32_t options = A(c, 1);
    if (!path) {
        R32(c, 0);
        return;
    }
    static const char *const frameworks[] = {"/Library/Frameworks/", "/System/Library/Frameworks/"};
    static const char *const libraries[] = {"/usr/local/lib/", "/usr/lib/"};
    const char *leaf = strrchr(path, '/');
    leaf = leaf ? leaf + 1 : path;
    const char *const *fallbacks = libraries;
    for (const char *p = strstr(path, ".framework/"); p; p = strstr(p + 1, ".framework/")) {
        const char *start = p;
        while (start > path && start[-1] != '/') --start;
        leaf = start;
        fallbacks = frameworks;
    }
    loader_lock();
    struct gimage *image = NULL;
    char tried[PATH_MAX];
    snprintf(tried, sizeof(tried), "%s", path);
    uint32_t header = add_image(c, tried, options, &image);
    for (int k = 0; !header && k < 2; ++k) {
        snprintf(tried, sizeof(tried), "%s%s", fallbacks[k], leaf);
        header = add_image(c, tried, options, &image);
    }
    loader_unlock();
    s32_debug("dyld: NSAddImage(%s, %x) -> %s %s", path, options, image ? "guest image" : header ? "host library" : "none",
              header ? tried : "");
    if (!header) {
        struct stat st;
        int missing = stat(path, &st) != 0;
        set_link_error(NSLinkEditOtherError, 0, path,
                       missing ? "image not found" : "not an i386 Mach-O library");
    }
    if (!header && !(options & NSADDIMAGE_OPTION_RETURN_ON_ERROR)) s32_warn("NSAddImage could not load %s", path);
    R32(c, header);
}

BRIDGE(b_ns_link_edit_error)
{
    uint32_t cell = link_error_cell();
    if (A(c, 0)) gw32(A(c, 0), gr32(cell));
    if (A(c, 1)) gw32(A(c, 1), gr32(cell + 4));
    if (A(c, 2)) gw32(A(c, 2), cell + 8);
    if (A(c, 3)) gw32(A(c, 3), cell + 8 + LINK_ERROR_FILE);
}

static int bridgesupport_type(const char *library, const char *name, char *type, size_t size)
{
    const char *framework = strstr(library, ".framework/");
    if (!framework) return 0;
    const char *leaf = framework;
    while (leaf > library && leaf[-1] != '/') --leaf;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%.*s.framework/Resources/BridgeSupport/%.*s.bridgesupport", (int)(framework - library),
             library, (int)(framework - leaf), leaf);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[4096], want[300];
    snprintf(want, sizeof(want), "<constant name='%s'", name);
    int found = 0;
    while (!found && fgets(line, sizeof(line), f)) {
        char *at = strstr(line, want);
        if (!at || (at[strlen(want)] != ' ' && at[strlen(want)] != '/')) continue;
        char *t = strstr(at, " type='");
        if (!t) t = strstr(at, " type64='");
        if (!t) continue;
        t = strchr(t, '\'') + 1;
        size_t n = strcspn(t, "'");
        if (n >= size) continue;
        memcpy(type, t, n);
        type[n] = 0;
        found = 1;
    }
    fclose(f);
    return found;
}

uint32_t s32_host_scalar_constant(const char *name)
{
    static struct { char name[128]; uint32_t cell; } cache[64];
    static int cached;
    if (name[0] != '_' || strlen(name) >= sizeof(cache[0].name)) return 0;
    for (int k = 0; k < cached; ++k)
        if (!strcmp(cache[k].name, name)) return cache[k].cell;
    const void *symbol = dlsym(RTLD_DEFAULT, name + 1);
    Dl_info info;
    char type[16];
    if (!symbol || !dladdr(symbol, &info) || !info.dli_fname || !bridgesupport_type(info.dli_fname, name + 1, type, sizeof(type)))
        return 0;
    uint32_t size;
    switch (type[0]) {
    case 'c': case 'C': case 'B': size = 1; break;
    case 's': case 'S': size = 2; break;
    case 'i': case 'I': case 'f': case 'l': case 'L': case 'q': case 'Q': size = 4; break;
    case 'd': size = 8; break;
    default: return 0;
    }
    uint32_t cell = bridge_data_alloc(8);
    if (type[0] == 'q' || type[0] == 'Q' || type[0] == 'l' || type[0] == 'L') gw32(cell, (uint32_t)*(const uint64_t *)symbol);
    else memcpy(g2h(cell), symbol, size);
    if (cached < 64) {
        snprintf(cache[cached].name, sizeof(cache[cached].name), "%s", name);
        cache[cached++].cell = cell;
    }
    s32_debug("dyld: %s is the host's %s constant", name, type);
    return cell;
}

static uint32_t lookup_in_image(uint32_t header, const char *name)
{
    if (!name) return 0;
    struct gimage *image = is_host_image(header) ? NULL : module_image(header);
    uint32_t address = is_host_image(header) ? loader_lookup_support(name) : image ? loader_lookup(image, name) : 0;
    if (!address && is_host_image(header)) address = bridge_lookup(name);
    if (!address && is_host_image(header)) address = s32_host_open()->recorded_constant(name);
    if (!address && is_host_image(header)) address = s32_host_open()->string_constant(name);
    if (!address && is_host_image(header)) address = s32_host_scalar_constant(name);
    if (!address) s32_debug("dyld: no %s in image %08x", name, header);
    return address;
}

BRIDGE(b_ns_lookup_symbol_in_image)
{
    uint32_t address = lookup_in_image(A(c, 0), AS(c, 1));
    if (!address && !(A(c, 2) & NSLOOKUPSYMBOLINIMAGE_OPTION_RETURN_ON_ERROR))
        s32_warn("NSLookupSymbolInImage found no %s", AS(c, 1) ? AS(c, 1) : "?");
    R32(c, symbol_for(address));
}

BRIDGE(b_ns_is_symbol_name_defined_in_image) { R32(c, lookup_in_image(A(c, 0), AS(c, 1)) ? 1 : 0); }

BRIDGE(b_ns_name_of_module)
{
    struct gimage *image = module_image(A(c, 0));
    R32(c, image ? s32_guest_image_name(image) : s32_bridged_library_name(A(c, 0)));
}

BRIDGE(b_ns_module_for_symbol)
{
    uint32_t address = symbol_address(A(c, 0));
    struct gimage *image = loader_image_at(address);
    R32(c, image ? image->header : s32_bridged_library_name(address) ? address : 0);
}

BRIDGE(b_time)
{
    time_t now = time(NULL);
    if (A(c, 0)) gw32(A(c, 0), (uint32_t)now);
    R32(c, (uint32_t)now);
}

BRIDGE(b_gettimeofday)
{
    struct timeval tv;
    struct timezone tz;
    int r = gettimeofday(&tv, A(c, 1) ? &tz : NULL);
    if (A(c, 0)) {
        struct g_timeval g = {(int32_t)tv.tv_sec, (int32_t)tv.tv_usec};
        memcpy(AP(c, 0), &g, sizeof(g));
    }
    if (A(c, 1)) {
        gw32(A(c, 1), (uint32_t)tz.tz_minuteswest);
        gw32(A(c, 1) + 4, (uint32_t)tz.tz_dsttime);
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_clock_legacy) { R32(c, (uint32_t)(clock() / 10000)); }
BRIDGE(b_clock) { R32(c, (uint32_t)clock()); }

static void give_clock(struct gcall *c, int (*get)(clockid_t, struct timespec *))
{
    struct timespec ts;
    int r = get((clockid_t)A(c, 0), &ts);
    if (!r && A(c, 1)) {
        struct g_timespec g = {(int32_t)ts.tv_sec, (int32_t)ts.tv_nsec};
        memcpy(AP(c, 1), &g, sizeof(g));
    }
    fail_errno(c, r);
}
BRIDGE(b_clock_gettime) { give_clock(c, clock_gettime); }
BRIDGE(b_clock_getres) { give_clock(c, clock_getres); }

static mach_timebase_info_data_t host_timebase;
static int host_ticks;
/* host * numer / denom below limit, as the high half of a product: factor is 2^(64 + shift) / denom rounded up */
static struct {
    uint64_t limit, factor;
    unsigned numer, shift;
} quick_time;
static pthread_once_t timebase_once = PTHREAD_ONCE_INIT;

static void read_timebase(void)
{
    mach_timebase_info(&host_timebase);
    host_ticks = getenv("S32_HOST_TIMEBASE") != NULL || host_timebase.numer == host_timebase.denom;
    if (host_ticks || host_timebase.denom < 2) return;
    quick_time.shift = 31 - (unsigned)__builtin_clz(host_timebase.denom - 1);
    unsigned __int128 whole = (unsigned __int128)1 << (64 + quick_time.shift);
    quick_time.factor = (uint64_t)((whole + host_timebase.denom - 1) / host_timebase.denom);
    quick_time.numer = host_timebase.numer;
    __atomic_store_n(&quick_time.limit, ((uint64_t)1 << 63) / host_timebase.numer, __ATOMIC_RELEASE);
}

uint64_t s32_time_to_guest(uint64_t host)
{
    if (__builtin_expect(host < __atomic_load_n(&quick_time.limit, __ATOMIC_ACQUIRE), 1))
        return (uint64_t)((unsigned __int128)(host * quick_time.numer) * quick_time.factor >> 64) >> quick_time.shift;
    pthread_once(&timebase_once, read_timebase);
    if (host_ticks || !host) return host;
    return (uint64_t)((unsigned __int128)host * host_timebase.numer / host_timebase.denom);
}

int s32_time_is_host(void)
{
    pthread_once(&timebase_once, read_timebase);
    return host_ticks;
}

uint64_t s32_time_to_host(uint64_t guest)
{
    pthread_once(&timebase_once, read_timebase);
    if (host_ticks || !guest) return guest;
    return (uint64_t)((unsigned __int128)guest * host_timebase.denom / host_timebase.numer);
}

static uint64_t l_mach_absolute_time(const uint32_t *args) { return s32_time_to_guest(mach_absolute_time()); }
BRIDGE(b_mach_absolute_time) { R64(c, l_mach_absolute_time(NULL)); }
const struct bridge_wide_leaf bridge_wide_leaves[] = {{b_mach_absolute_time, l_mach_absolute_time}};
const unsigned bridge_wide_leaf_count = sizeof(bridge_wide_leaves) / sizeof(bridge_wide_leaves[0]);
BRIDGE(b_mach_timebase_info)
{
    pthread_once(&timebase_once, read_timebase);
    gw32(A(c, 0), host_ticks ? host_timebase.numer : 1);
    gw32(A(c, 0) + 4, host_ticks ? host_timebase.denom : 1);
    R32(c, KERN_SUCCESS);
}
BRIDGE(b_mach_wait_until)
{
    int point = bridge_cancel_point_begin();
    uint64_t until = s32_time_to_host((uint64_t)AQ(c, 0)), now = mach_absolute_time();
    int r = until > now ? s32_sleep((uint64_t)((unsigned __int128)(until - now) * host_timebase.numer / host_timebase.denom), NULL) : 0;
    bridge_cancel_point_end(point);
    R32(c, r ? KERN_ABORTED : KERN_SUCCESS);
}
BRIDGE(b_usleep)
{
    int point = bridge_cancel_point_begin();
    int r = s32_sleep((uint64_t)A(c, 0) * 1000, NULL);
    bridge_cancel_point_end(point);
    fail_errno(c, r);
}
BRIDGE(b_sleep)
{
    s32_main_works();
    int point = bridge_cancel_point_begin();
    unsigned r = sleep(A(c, 0));
    bridge_cancel_point_end(point);
    R32(c, r);
}
BRIDGE(b_nanosleep)
{
    struct g_timespec g;
    memcpy(&g, AP(c, 0), sizeof(g));
    if (g.tv_sec < 0 || (uint32_t)g.tv_nsec >= 1000000000u) {
        errno = EINVAL;
        fail_errno(c, -1);
        return;
    }
    uint64_t left;
    int point = bridge_cancel_point_begin();
    int r = s32_sleep((uint64_t)g.tv_sec * 1000000000 + (uint64_t)g.tv_nsec, &left);
    bridge_cancel_point_end(point);
    if (r && A(c, 1)) {
        struct g_timespec out = {(int32_t)(left / 1000000000), (int32_t)(left % 1000000000)};
        memcpy(AP(c, 1), &out, sizeof(out));
    }
    fail_errno(c, r);
}

struct zone_cache {
    char *name;
    uint32_t guest;
    struct zone_cache *next;
};
static struct zone_cache *zones;
static pthread_mutex_t zone_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t guest_zone(const char *name)
{
    if (!name) return 0;
    pthread_mutex_lock(&zone_lock);
    struct zone_cache *z;
    for (z = zones; z; z = z->next) {
        if (!strcmp(z->name, name)) break;
    }
    if (!z) {
        z = calloc(1, sizeof(*z));
        z->name = strdup(name);
        z->guest = gstrdup(name);
        z->next = zones;
        zones = z;
    }
    uint32_t g = z->guest;
    pthread_mutex_unlock(&zone_lock);
    return g;
}

static void tm_to_guest(const struct tm *h, uint32_t address)
{
    struct g_tm g = {h->tm_sec, h->tm_min, h->tm_hour, h->tm_mday, h->tm_mon, h->tm_year,
                     h->tm_wday, h->tm_yday, h->tm_isdst, (int32_t)h->tm_gmtoff, guest_zone(h->tm_zone)};
    memcpy(g2h(address), &g, sizeof(g));
}

static void tm_from_guest(uint32_t address, struct tm *h)
{
    struct g_tm g;
    memcpy(&g, g2h(address), sizeof(g));
    memset(h, 0, sizeof(*h));
    h->tm_sec = g.tm_sec;
    h->tm_min = g.tm_min;
    h->tm_hour = g.tm_hour;
    h->tm_mday = g.tm_mday;
    h->tm_mon = g.tm_mon;
    h->tm_year = g.tm_year;
    h->tm_wday = g.tm_wday;
    h->tm_yday = g.tm_yday;
    h->tm_isdst = g.tm_isdst;
    h->tm_gmtoff = g.tm_gmtoff;
    h->tm_zone = g.tm_zone ? (char *)g2h(g.tm_zone) : NULL;
}

void s32_tm_to_guest(const struct tm *h, uint32_t address) { tm_to_guest(h, address); }
void s32_tm_from_guest(uint32_t address, struct tm *h) { tm_from_guest(address, h); }

static _Thread_local uint32_t static_tm;

static uint32_t thread_tm(void)
{
    if (!static_tm) static_tm = gcalloc(1, sizeof(struct g_tm));
    return static_tm;
}

BRIDGE(b_localtime)
{
    time_t t = (time_t)(int32_t)gr32(A(c, 0));
    struct tm h;
    if (!localtime_r(&t, &h)) {
        R32(c, 0);
        return;
    }
    uint32_t out = thread_tm();
    tm_to_guest(&h, out);
    R32(c, out);
}
BRIDGE(b_gmtime)
{
    time_t t = (time_t)(int32_t)gr32(A(c, 0));
    struct tm h;
    if (!gmtime_r(&t, &h)) {
        R32(c, 0);
        return;
    }
    uint32_t out = thread_tm();
    tm_to_guest(&h, out);
    R32(c, out);
}
BRIDGE(b_localtime_r)
{
    time_t t = (time_t)(int32_t)gr32(A(c, 0));
    struct tm h;
    if (!localtime_r(&t, &h)) {
        R32(c, 0);
        return;
    }
    tm_to_guest(&h, A(c, 1));
    R32(c, A(c, 1));
}
BRIDGE(b_gmtime_r)
{
    time_t t = (time_t)(int32_t)gr32(A(c, 0));
    struct tm h;
    if (!gmtime_r(&t, &h)) {
        R32(c, 0);
        return;
    }
    tm_to_guest(&h, A(c, 1));
    R32(c, A(c, 1));
}
BRIDGE(b_mktime)
{
    struct tm h;
    tm_from_guest(A(c, 0), &h);
    time_t t = mktime(&h);
    tm_to_guest(&h, A(c, 0));
    R32(c, (uint32_t)t);
}
BRIDGE(b_timegm)
{
    struct tm h;
    tm_from_guest(A(c, 0), &h);
    time_t t = timegm(&h);
    tm_to_guest(&h, A(c, 0));
    R32(c, (uint32_t)t);
}
BRIDGE(b_strftime)
{
    struct tm h;
    tm_from_guest(A(c, 3), &h);
    R32(c, (uint32_t)strftime(AP(c, 0), A(c, 1), AS(c, 2), &h));
}
BRIDGE(b_difftime) { RD(c, difftime((time_t)(int32_t)A(c, 0), (time_t)(int32_t)A(c, 1))); }

static _Thread_local uint32_t static_ctime;

BRIDGE(b_ctime)
{
    time_t t = (time_t)(int32_t)gr32(A(c, 0));
    char buffer[64];
    if (!ctime_r(&t, buffer)) {
        R32(c, 0);
        return;
    }
    if (!static_ctime) static_ctime = gcalloc(1, 64);
    strcpy(g2h(static_ctime), buffer);
    R32(c, static_ctime);
}
BRIDGE(b_asctime)
{
    struct tm h;
    tm_from_guest(A(c, 0), &h);
    char buffer[64];
    if (!asctime_r(&h, buffer)) {
        R32(c, 0);
        return;
    }
    if (!static_ctime) static_ctime = gcalloc(1, 64);
    strcpy(g2h(static_ctime), buffer);
    R32(c, static_ctime);
}
static uint32_t timezone_cell, daylight_cell, tzname_cell;

static void zone_values_out(void)
{
    if (tzname_cell) {
        char **names = &S32_SYMBOL(char *, "tzname");
        gw32(tzname_cell, guest_zone(names[0]));
        gw32(tzname_cell + 4, guest_zone(names[1]));
    }
    if (timezone_cell) gw32(timezone_cell, (uint32_t)(int32_t)S32_SYMBOL(long, "timezone"));
    if (daylight_cell) gw32(daylight_cell, (uint32_t)S32_SYMBOL(int, "daylight"));
}

BRIDGE(b_tzset)
{
    tzset();
    zone_values_out();
}

static void init_tzname(uint32_t address)
{
    tzset();
    tzname_cell = address;
    zone_values_out();
}

static void init_timezone(uint32_t address)
{
    tzset();
    timezone_cell = address;
    zone_values_out();
}

static void init_daylight(uint32_t address)
{
    tzset();
    daylight_cell = address;
    zone_values_out();
}

static void init_page_size(uint32_t address) { gw32(address, GMEM_PAGE); }
static void init_page_mask(uint32_t address) { gw32(address, GMEM_PAGE - 1); }
static void init_page_shift(uint32_t address) { gw32(address, 12); }

static void init_in6addr(uint32_t address, uint8_t first, uint8_t second, uint8_t last)
{
    uint8_t *a = g2h(address);
    memset(a, 0, 16);
    a[0] = first;
    a[1] = second;
    a[15] = last;
}

static void init_in6addr_any(uint32_t address) { init_in6addr(address, 0, 0, 0); }
static void init_in6addr_loopback(uint32_t address) { init_in6addr(address, 0, 0, 1); }
static void init_in6addr_nodelocal_allnodes(uint32_t address) { init_in6addr(address, 0xff, 0x01, 1); }
static void init_in6addr_linklocal_allnodes(uint32_t address) { init_in6addr(address, 0xff, 0x02, 1); }
static void init_in6addr_linklocal_allrouters(uint32_t address) { init_in6addr(address, 0xff, 0x02, 2); }

static const char system_version_path[] = "/System/Library/CoreServices/SystemVersion.plist";
static char system_version_copy[PATH_MAX];
static pthread_once_t system_version_once = PTHREAD_ONCE_INIT;

static const struct os_release {
    int minor, bugfix;
    const char *build, *darwin, *kernel;
    double corefoundation, foundation, appkit;
    float toolbox;
} os_releases[] = {
    {6, 8, "10K549", "10.8.0", "Tue Jun  7 16:33:36 PDT 2011; root:xnu-1504.15.3~1/RELEASE_I386",
     550.43, 751.62, 1038.36, 463},
    {7, 5, "11G63", "11.4.2", "Thu Aug 23 16:25:48 PDT 2012; root:xnu-1699.32.7~1/RELEASE_X86_64",
     635.21, 833.25, 1138.51, 569},
    {8, 5, "12F45", "12.5.0", "Sun Sep 29 13:33:47 PDT 2013; root:xnu-2050.48.12~1/RELEASE_X86_64",
     744.19, 945.18, 1187.4, 625},
    {9, 5, "13F34", "13.4.0", "Sun Aug 17 19:50:11 PDT 2014; root:xnu-2422.115.4~1/RELEASE_X86_64",
     855.17, 1056.13, 1265.21, 698},
    {10, 5, "14F27", "14.5.0", "Wed Jul 29 02:26:53 PDT 2015; root:xnu-2782.40.9~1/RELEASE_X86_64",
     1153.18, 1154.0, 1348.17, 758.7},
    {11, 6, "15G31", "15.6.0", "Thu Jun 23 18:25:34 PDT 2016; root:xnu-3248.60.10~1/RELEASE_X86_64",
     1258.1, 1258.0, 1404.47, 807.2},
    {12, 6, "16G29", "16.7.0", "Thu Jun 15 17:36:27 PDT 2017; root:xnu-3789.70.16~2/RELEASE_X86_64",
     1349.0, 1349.0, 1504.83, 857.8},
    {13, 6, "17G66", "17.7.0", "Thu Jun 21 22:53:14 PDT 2018; root:xnu-4570.71.2~1/RELEASE_X86_64",
     1454.0, 1454.0, 1561.6, 911.1},
    {14, 6, "18G84", "18.7.0", "Tue Aug 20 16:57:14 PDT 2019; root:xnu-4903.271.2~2/RELEASE_X86_64",
     1575.0, 1575.0, 1671.6, 918.7},
};

static uint32_t main_version_min(uint32_t *sdk)
{
    uint32_t header = main_header();
    *sdk = 0;
    if (gmem_page_prot(header) < 0 || gr32(header) != 0xfeedfaceu) return 0;
    uint32_t ncmds = gr32(header + 16), at = header + 28;
    for (uint32_t k = 0; k < ncmds; ++k) {
        uint32_t cmd = gr32(at), size = gr32(at + 4);
        if (cmd == 0x24 && size >= 16) {
            *sdk = gr32(at + 12);
            return gr32(at + 8);
        }
        if (size < 8) break;
        at += size;
    }
    return 0;
}

static const struct os_release *reported_release(void)
{
    static const struct os_release *chosen;
    if (chosen) return chosen;
    int minor = 6;
    const char *text = getenv("S32_OS_VERSION");
    if (text && !strncmp(text, "10.", 3)) {
        minor = atoi(text + 3);
    } else if (loader_main) {
        uint32_t sdk, least = main_version_min(&sdk);
        int least_minor = least >> 16 == 10 ? (int)(least >> 8 & 0xff) : 0;
        int sdk_minor = sdk >> 16 == 10 ? (int)(sdk >> 8 & 0xff) : 0;
        const char *path = loader_process.executable_path, *end = NULL;
        for (const char *found = path; found && (found = strstr(found, "/Contents/MacOS/")); ++found) end = found;
        if (end) {
            char bundle[PATH_MAX];
            int asked = 0, made_with = 0;
            snprintf(bundle, sizeof(bundle), "%.*s", (int)(end - path), path);
            s32_host_open()->bundle_releases(bundle, &asked, &made_with);
            if (asked > least_minor) least_minor = asked;
            if (!sdk_minor) sdk_minor = made_with;
        }
        minor = least_minor > sdk_minor ? least_minor : sdk_minor;
    } else {
        return &os_releases[0];
    }
    if (minor < 6) minor = 6;
    if (minor > 14) minor = 14;
    chosen = &os_releases[minor - 6];
    return chosen;
}

/* As Apple's dyld found it: programs from before the SDK stood in the file are told apart by the libSystem they were linked with. */
static int linked_with(void)
{
    static const struct { uint32_t libsystem; int minor; } known[] = {
        {1197 << 16, 9}, {169 << 16 | 3 << 8, 8}, {159 << 16, 7}, {123 << 16, 6}, {111 << 16, 5}, {88 << 16, 4},
    };
    uint32_t sdk, linked = s32_linked_version(loader_main, "System");
    main_version_min(&sdk);
    if (sdk >> 16 == 10) return (int)(sdk >> 8 & 0xff);
    for (size_t k = 0; linked != UINT32_MAX && k < sizeof(known) / sizeof(known[0]); ++k)
        if (linked >= known[k].libsystem) return known[k].minor;
    return 6;
}

int s32_sdk_release(void)
{
    static int chosen;
    int minor = __atomic_load_n(&chosen, __ATOMIC_RELAXED);
    if (minor) return minor;
    if (!loader_main) return 6;
    const char *text = getenv("S32_SDK_VERSION");
    minor = text && !strncmp(text, "10.", 3) ? atoi(text + 3) : linked_with();
    if (minor < 4) minor = 4;
    if (minor > 14) minor = 14;
    __atomic_store_n(&chosen, minor, __ATOMIC_RELAXED);
    return minor;
}

int s32_os_release(void) { return reported_release()->minor; }

/* 32-bit programs that read thread values without a call expect them 0x48 bytes into the thread before 10.7, and at its start since. */
uint32_t s32_tsd_offset(void) { return reported_release()->minor < 7 ? 0x48 : 0; }

static void kernel_version(char *out, size_t size)
{
    const struct os_release *r = reported_release();
    snprintf(out, size, "Darwin Kernel Version %s: %s", r->darwin, r->kernel);
}

void s32_os_version(int *minor, int *bugfix)
{
    const struct os_release *r = reported_release();
    *minor = r->minor;
    *bugfix = r->bugfix;
}

const char *s32_os_build(void) { return reported_release()->build; }

void s32_framework_versions(double *corefoundation, double *foundation, double *appkit)
{
    const struct os_release *r = reported_release();
    *corefoundation = r->corefoundation;
    *foundation = r->foundation;
    *appkit = r->appkit;
}

float s32_toolbox_version(void) { return reported_release()->toolbox; }

static void write_system_version(void)
{
    const struct os_release *r = reported_release();
    char text[1024];
    int length = snprintf(text, sizeof(text),
                          "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                          "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
                          "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
                          "<plist version=\"1.0\">\n"
                          "<dict>\n"
                          "\t<key>ProductBuildVersion</key>\n"
                          "\t<string>%s</string>\n"
                          "\t<key>ProductCopyright</key>\n"
                          "\t<string>1983-2011 Apple Inc.</string>\n"
                          "\t<key>ProductName</key>\n"
                          "\t<string>Mac OS X</string>\n"
                          "\t<key>ProductUserVisibleVersion</key>\n"
                          "\t<string>10.%d.%d</string>\n"
                          "\t<key>ProductVersion</key>\n"
                          "\t<string>10.%d.%d</string>\n"
                          "</dict>\n"
                          "</plist>\n",
                          r->build, r->minor, r->bugfix, r->minor, r->bugfix);
    if (length <= 0 || length >= (int)sizeof(text)) return;
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    size_t n = strlen(tmp);
    char dir[PATH_MAX], path[PATH_MAX], temp[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s%s32Silicon", tmp, n && tmp[n - 1] == '/' ? "" : "/");
    mkdir(dir, 0700);
    snprintf(path, sizeof(path), "%s/SystemVersion-10.%d.%d.plist", dir, r->minor, r->bugfix);
    snprintf(temp, sizeof(temp), "%s.%d", path, (int)getpid());
    int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    int ok = write(fd, text, (size_t)length) == (ssize_t)length;
    ok = close(fd) == 0 && ok;
    if (ok && rename(temp, path) == 0) snprintf(system_version_copy, sizeof(system_version_copy), "%s", path);
    else unlink(temp);
}

void s32_note_refused(const char *path)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint32_t seen[32];
    static int count;
    int saved = errno;
    if ((saved != EACCES && saved != EPERM && saved != EROFS) || !path || !*path) return;
    uint32_t hash = 2166136261u;
    for (const char *p = path; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
    pthread_mutex_lock(&lock);
    int fresh = count < 32;
    for (int k = 0; k < count && fresh; ++k) fresh = seen[k] != hash;
    if (fresh) seen[count++] = hash;
    pthread_mutex_unlock(&lock);
    if (fresh) s32_warn("no permission to change %s: %s", path, strerror(saved));
    errno = saved;
}

void s32_note_unwritable(const char *path)
{
    char there[PATH_MAX];
    int saved = errno;
    snprintf(there, sizeof(there), "%s", path);
    while (access(there, F_OK) != 0 && errno == ENOENT) {
        char *slash = strrchr(there, '/');
        if (!slash || slash == there) break;
        *slash = 0;
    }
    if (access(there, W_OK) != 0) s32_note_refused(path);
    errno = saved;
}

static int of_the_system(const char *path)
{
    static const char *const system[] = {"/System/", "/usr/", "/dev/", "/etc/", "/var/", "/private/etc/", "/private/var/db/", "/Library/"};
    static const char programs[] = "/Library/Application Support/";
    for (size_t k = 0; strncmp(path, programs, sizeof(programs) - 1) && k < sizeof(system) / sizeof(system[0]); ++k)
        if (!strncmp(path, system[k], strlen(system[k]))) return 1;
    return 0;
}

/* errno says how a file that the program wanted to read could not be found */
void s32_note_missing(const char *path)
{
    if ((errno != ENOENT && errno != ENOTDIR) || !path || !*path || of_the_system(path)) return;
    s32_record_note("looked for %s, which is not there", path);
    s32_end_missing(path);
}

void s32_note_closed(const char *path)
{
    if ((errno == EACCES || errno == EPERM) && path && *path && !of_the_system(path)) s32_record_note("could not read %s: %s", path, strerror(errno));
}

const char *s32_system_file(const char *path)
{
    if (path && !strcmp(path, system_version_path)) {
        pthread_once(&system_version_once, write_system_version);
        return system_version_copy[0] ? system_version_copy : path;
    }
    s32_note_settings(path);
    return s32_old_path(path);
}

BRIDGE(b_open)
{
    int r = open((A(c, 1) & (O_CREAT | O_TRUNC) ? s32_new_file : s32_read_file)(AS(c, 0)), (int)A(c, 1), (int)A(c, 2));
    if (r < 0 && (A(c, 1) & (O_ACCMODE | O_CREAT))) s32_note_refused(AS(c, 0));
    if (r < 0) s32_note_missing(AS(c, 0));
    else s32_end_opened(AS(c, 0), (A(c, 1) & O_ACCMODE) != O_RDONLY);
    if (r < 0 && !(A(c, 1) & (O_ACCMODE | O_CREAT))) s32_note_closed(AS(c, 0));
    fail_errno(c, r);
}
static const char *file_at(int folder, const char *path, const char *(*map)(const char *))
{
    return folder != AT_FDCWD && path && *path != '/' ? path : map(path);
}
BRIDGE(b_openat)
{
    const char *path = file_at((int)A(c, 0), AS(c, 1), (int)A(c, 2) & O_CREAT ? s32_new_file : s32_system_file);
    fail_errno(c, openat((int)A(c, 0), path, (int)A(c, 2), (int)A(c, 3)));
}
BRIDGE(b_close) { fail_errno(c, close((int)A(c, 0))); }
BRIDGE(b_read)
{
    ssize_t r = read((int)A(c, 0), AP(c, 1), A(c, 2));
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_write)
{
    ssize_t r = write((int)A(c, 0), AP(c, 1), A(c, 2));
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_pread)
{
    ssize_t r = pread((int)A(c, 0), AP(c, 1), A(c, 2), (off_t)AQ(c, 3));
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_pwrite)
{
    ssize_t r = pwrite((int)A(c, 0), AP(c, 1), A(c, 2), (off_t)AQ(c, 3));
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_lseek)
{
    off_t r = lseek((int)A(c, 0), (off_t)AQ(c, 1), (int)A(c, 3));
    if (r < 0) guest_set_errno(errno);
    R64(c, (uint64_t)r);
}
BRIDGE(b_ftruncate) { fail_errno(c, ftruncate((int)A(c, 0), (off_t)AQ(c, 1))); }
BRIDGE(b_truncate) { fail_errno(c, truncate(s32_system_file(AS(c, 0)), (off_t)AQ(c, 1))); }
BRIDGE(b_fsync) { fail_errno(c, fsync((int)A(c, 0))); }
BRIDGE(b_dup) { fail_errno(c, dup((int)A(c, 0))); }
BRIDGE(b_dup2) { fail_errno(c, dup2((int)A(c, 0), (int)A(c, 1))); }
BRIDGE(b_pipe)
{
    int fds[2];
    int r = pipe(fds);
    if (!r) {
        gw32(A(c, 0), (uint32_t)fds[0]);
        gw32(A(c, 0) + 4, (uint32_t)fds[1]);
    }
    fail_errno(c, r);
}
BRIDGE(b_isatty)
{
    int r = isatty((int)A(c, 0));
    if (!r) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_access)
{
    int r = s32_access(s32_system_file(AS(c, 0)), (int)A(c, 1));
    if (r < 0 && (A(c, 1) & W_OK)) s32_note_refused(AS(c, 0));
    if (r < 0) s32_note_missing(AS(c, 0));
    fail_errno(c, r);
}
BRIDGE(b_unlink) { fail_errno(c, unlink(s32_system_file(AS(c, 0)))); }
BRIDGE(b_rmdir) { fail_errno(c, rmdir(s32_system_file(AS(c, 0)))); }
BRIDGE(b_mkdir)
{
    int r = mkdir(s32_new_file(AS(c, 0)), (mode_t)A(c, 1));
    if (r < 0) s32_note_refused(AS(c, 0));
    fail_errno(c, r);
}
BRIDGE(b_chdir) { fail_errno(c, s32_chdir(chdir(s32_system_file(AS(c, 0))))); }
BRIDGE(b_fchdir) { fail_errno(c, s32_chdir(fchdir((int)A(c, 0)))); }
BRIDGE(b_chmod) { fail_errno(c, chmod(s32_system_file(AS(c, 0)), (mode_t)A(c, 1))); }
BRIDGE(b_fchmod) { fail_errno(c, fchmod((int)A(c, 0), (mode_t)A(c, 1))); }
BRIDGE(b_umask) { R32(c, umask((mode_t)A(c, 0))); }
BRIDGE(b_symlink) { fail_errno(c, symlink(AS(c, 0), s32_new_file(AS(c, 1)))); }
BRIDGE(b_link) { fail_errno(c, link(s32_system_file(AS(c, 0)), s32_new_file(AS(c, 1)))); }
BRIDGE(b_readlink)
{
    ssize_t r = -1;
    if (s32_is_shown_folder(AS(c, 0))) errno = EINVAL;
    else r = readlink(s32_system_file(AS(c, 0)), AP(c, 1), A(c, 2));
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
BRIDGE(b_getcwd)
{
    char buffer[PATH_MAX];
    if (!getcwd(buffer, sizeof(buffer))) {
        guest_set_errno(errno);
        R32(c, 0);
        return;
    }
    s32_show_folder(buffer, sizeof(buffer));
    size_t needed = strlen(buffer) + 1;
    if (!A(c, 0)) {
        R32(c, gstrdup(buffer));
        return;
    }
    if (A(c, 1) < needed) {
        guest_set_errno(ERANGE);
        R32(c, 0);
        return;
    }
    memcpy(AP(c, 0), buffer, needed);
    R32(c, A(c, 0));
}
BRIDGE(b_realpath)
{
    char buffer[PATH_MAX];
    if (!realpath(s32_system_file(AS(c, 0)), buffer)) {
        guest_set_errno(errno);
        if (A(c, 1)) strlcpy(AP(c, 1), buffer, PATH_MAX);
        R32(c, 0);
        return;
    }
    s32_show_folder(buffer, sizeof(buffer));
    if (!A(c, 1)) {
        R32(c, gstrdup(buffer));
        return;
    }
    strlcpy(AP(c, 1), buffer, PATH_MAX);
    R32(c, A(c, 1));
}
BRIDGE(b_getpagesize) { R32(c, 4096); }
BRIDGE(b_sysconf)
{
    int name = (int)A(c, 0);
    long r = name == _SC_PAGESIZE ? 4096 : sysconf(name);
    if (r > INT32_MAX) r = INT32_MAX;
    R32(c, (uint32_t)(int32_t)r);
}

BRIDGE(b_fcntl)
{
    int fd = (int)A(c, 0), cmd = (int)A(c, 1);
    int r;
    switch (cmd) {
    case F_GETPATH:
    case F_GETPATH_NOFIRMLINK:
        r = fcntl(fd, cmd, AP(c, 2));
        if (r >= 0) s32_show_folder(AP(c, 2), PATH_MAX);
        break;
    case F_GETLK:
    case F_SETLK:
    case F_SETLKW:
    case F_GETLKPID:
    case F_OFD_GETLK:
    case F_OFD_SETLK:
    case F_OFD_SETLKW:
    case F_PREALLOCATE:
    case F_SETSIZE:
    case F_RDADVISE:
    case F_LOG2PHYS:
    case F_LOG2PHYS_EXT:
    case F_PUNCHHOLE:
    case F_TRIM_ACTIVE_FILE:
    case F_SPECULATIVE_READ:
        r = fcntl(fd, cmd, AP(c, 2));
        break;
    case F_SETLKWTIMEOUT:
    case F_OFD_SETLKWTIMEOUT: {
        struct flocktimeout limited;
        const uint32_t time = A(c, 2) + (uint32_t)sizeof(limited.fl);
        memcpy(&limited.fl, AP(c, 2), sizeof(limited.fl));
        limited.timeout = (struct timespec){(int32_t)gr32(time), (int32_t)gr32(time + 4)};
        r = fcntl(fd, cmd, &limited);
        break;
    }
    default:
        r = fcntl(fd, cmd, (int)A(c, 2));
        break;
    }
    fail_errno(c, r);
}

enum {
    G_SIOCGIFCONF = 0xc0086924u,  /* int, pointer */
    G_SIOCGIFMEDIA = 0xc0286938u, /* ends in a pointer to int */
    G_SIOCIFGCLONERS = 0xc00c6981u,
    G_IFMEDIAREQ = 40,
};

static size_t interface_step(const struct ifreq *i)
{
    size_t length = i->ifr_addr.sa_len;
    return IFNAMSIZ + (length > sizeof(struct sockaddr) ? length : sizeof(struct sockaddr));
}

static int has_ipv4(const char *all, int size, const char *name)
{
    for (const char *at = all; at < all + size; at += interface_step((const void *)at)) {
        const struct ifreq *i = (const void *)at;
        if (i->ifr_addr.sa_family == AF_INET && !strncmp(i->ifr_name, name, IFNAMSIZ)) return 1;
    }
    return 0;
}

int s32_vpn(char name[IFNAMSIZ]);

/* Loopback and one en0, which has the hardware address of en0 and the IPv4 address of the tunnel. Games look for the names that Macs
   of their time had, and pass over a utun. */
static int vpn_list(const char *all, int size, const char *tunnel, char *out, int room)
{
    const struct { const char *name; int family; } parts[] = {{"lo0", AF_LINK}, {"lo0", AF_INET}, {"en0", AF_LINK}, {tunnel, AF_INET}};
    int used = 0;
    for (int k = 0; k < 4; ++k) {
        for (const char *at = all; at < all + size; at += interface_step((const void *)at)) {
            const struct ifreq *i = (const void *)at;
            int length = (int)interface_step(i);
            if (i->ifr_addr.sa_family != parts[k].family || strncmp(i->ifr_name, parts[k].name, IFNAMSIZ)) continue;
            if (used + length > room) return used;
            memcpy(out + used, at, (size_t)length);
            if (k == 3) strncpy(out + used, "en0", IFNAMSIZ);
            used += length;
        }
    }
    return used;
}

/* What such a program then asks about en0 */
static int vpn_query(int fd, unsigned long request, struct ifreq *g, const char *tunnel)
{
    struct ifreq i = {0}, mask = {0};
    strlcpy(i.ifr_name, tunnel, IFNAMSIZ);
    strlcpy(mask.ifr_name, tunnel, IFNAMSIZ);
    int r = ioctl(fd, request == SIOCGIFBRDADDR ? SIOCGIFADDR : request, &i);
    if (!r && request == SIOCGIFBRDADDR && !(r = ioctl(fd, SIOCGIFNETMASK, &mask)))
        ((struct sockaddr_in *)&i.ifr_addr)->sin_addr.s_addr |= ~((struct sockaddr_in *)&mask.ifr_addr)->sin_addr.s_addr;
    if (!r && request == SIOCGIFFLAGS) i.ifr_flags = (short)((i.ifr_flags & ~IFF_POINTOPOINT) | IFF_BROADCAST | IFF_MULTICAST);
    if (!r) g->ifr_ifru = i.ifr_ifru;
    return r;
}

/* Today's Macs have dozens of interfaces, and a program with the small buffer of its time loses the one with the network's
   address. When the whole list does not fit, it gets the interfaces that have an IPv4 address, without their IPv6 ones. */
static int interface_list(int fd, uint32_t g)
{
    static __thread char all[65536];
    int room = (int)gr32(g);
    char *out = gp(gr32(g + 4));
    struct ifconf full = {.ifc_len = sizeof(all)};
    full.ifc_buf = all;
    char tunnel[IFNAMSIZ];
    if (out && room > 0 && s32_vpn(tunnel) && !ioctl(fd, SIOCGIFCONF, &full)) {
        gw32(g, (uint32_t)vpn_list(all, full.ifc_len, tunnel, out, room));
        return 0;
    }
    full.ifc_len = sizeof(all);
    if (out && room > 0 && !ioctl(fd, SIOCGIFCONF, &full) && full.ifc_len > room) {
        int used = 0;
        for (const char *at = all; at < all + full.ifc_len; at += interface_step((const void *)at)) {
            const struct ifreq *i = (const void *)at;
            int size = (int)interface_step(i);
            if (i->ifr_addr.sa_family == AF_INET6 || !has_ipv4(all, full.ifc_len, i->ifr_name)) continue;
            if (used + size > room) break;
            memcpy(out + used, at, (size_t)size);
            used += size;
        }
        gw32(g, (uint32_t)used);
        return 0;
    }
    struct ifconf list = {.ifc_len = room};
    list.ifc_buf = out;
    int r = ioctl(fd, SIOCGIFCONF, &list);
    if (!r) gw32(g, (uint32_t)list.ifc_len);
    return r;
}

static int interface_media(int fd, uint32_t g)
{
    struct ifmediareq media;
    memset(&media, 0, sizeof(media));
    memcpy(&media, g2h(g), G_IFMEDIAREQ - 4);
    media.ifm_ulist = gp(gr32(g + G_IFMEDIAREQ - 4));
    int r = ioctl(fd, SIOCGIFMEDIA, &media);
    if (!r) memcpy(g2h(g), &media, G_IFMEDIAREQ - 4);
    return r;
}

BRIDGE(b_ioctl)
{
    unsigned long request = A(c, 1);
    int fd = (int)A(c, 0), r;
    char tunnel[IFNAMSIZ];
    if (request == G_SIOCGIFCONF) {
        r = interface_list(fd, A(c, 2));
    } else if ((request == SIOCGIFADDR || request == SIOCGIFNETMASK || request == SIOCGIFBRDADDR || request == SIOCGIFFLAGS) &&
               A(c, 2) && !strncmp(AP(c, 2), "en0", IFNAMSIZ) && s32_vpn(tunnel)) {
        r = vpn_query(fd, request, AP(c, 2), tunnel);
    } else if (request == G_SIOCGIFMEDIA) {
        r = interface_media(fd, A(c, 2));
    } else if (request == G_SIOCIFGCLONERS) {
        struct if_clonereq clones = {.ifcr_count = (int)gr32(A(c, 2) + 4), .ifcr_buffer = gp(gr32(A(c, 2) + 8))};
        r = ioctl(fd, SIOCIFGCLONERS, &clones);
        if (!r) gw32(A(c, 2), (uint32_t)clones.ifcr_total);
    } else if ((request & IOC_INOUT) && IOCPARM_LEN(request)) {
        r = ioctl(fd, request, AP(c, 2));
    } else {
        r = ioctl(fd, request, (int)A(c, 2));
    }
    fail_errno(c, r);
}

BRIDGE(b_check_fd_set)
{
    int32_t fd = (int32_t)A(c, 0);
    R32(c, fd >= 0 && (A(c, 2) || fd < FD_SETSIZE));
}

BRIDGE(b_select)
{
    struct timeval tv, *timeout = NULL;
    if (A(c, 4)) {
        struct g_timeval g;
        memcpy(&g, AP(c, 4), sizeof(g));
        tv.tv_sec = g.tv_sec;
        tv.tv_usec = g.tv_usec;
        timeout = &tv;
    }
    if (timeout && !A(c, 1) && !A(c, 2) && !A(c, 3) && tv.tv_sec >= 0 && (uint32_t)tv.tv_usec < 1000000) {
        fail_errno(c, s32_sleep((uint64_t)tv.tv_sec * 1000000000 + (uint64_t)tv.tv_usec * 1000, NULL));
        return;
    }
    int r = select((int)A(c, 0), AP(c, 1), AP(c, 2), AP(c, 3), timeout);
    if (timeout) {
        struct g_timeval g = {(int32_t)tv.tv_sec, (int32_t)tv.tv_usec};
        memcpy(AP(c, 4), &g, sizeof(g));
    }
    fail_errno(c, r);
}

BRIDGE(b_poll) { fail_errno(c, poll(AP(c, 0), A(c, 1), (int)A(c, 2))); }

BRIDGE(b_writev)
{
    int count = (int)A(c, 2);
    if (count < 0 || count > 1024) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    struct iovec vectors[1024];
    for (int k = 0; k < count; ++k) {
        vectors[k].iov_base = gp(gr32(A(c, 1) + 8 * (uint32_t)k));
        vectors[k].iov_len = gr32(A(c, 1) + 8 * (uint32_t)k + 4);
    }
    ssize_t r = writev((int)A(c, 0), vectors, count);
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

BRIDGE(b_readv)
{
    int count = (int)A(c, 2);
    if (count < 0 || count > 1024) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    struct iovec vectors[1024];
    for (int k = 0; k < count; ++k) {
        vectors[k].iov_base = gp(gr32(A(c, 1) + 8 * (uint32_t)k));
        vectors[k].iov_len = gr32(A(c, 1) + 8 * (uint32_t)k + 4);
    }
    ssize_t r = readv((int)A(c, 0), vectors, count);
    if (r < 0) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}

static void timespec_out(struct g_timespec *g, struct timespec t)
{
    g->tv_sec = (int32_t)t.tv_sec;
    g->tv_nsec = (int32_t)t.tv_nsec;
}

static void stat_out(uint32_t address, const struct stat *s)
{
    struct g_stat g;
    memset(&g, 0, sizeof(g));
    g.st_dev = s->st_dev;
    g.st_ino = (uint32_t)s->st_ino;
    g.st_mode = s->st_mode;
    g.st_nlink = s->st_nlink;
    g.st_uid = s->st_uid;
    g.st_gid = s->st_gid;
    g.st_rdev = s->st_rdev;
    timespec_out(&g.st_atimespec, s->st_atimespec);
    timespec_out(&g.st_mtimespec, s->st_mtimespec);
    timespec_out(&g.st_ctimespec, s->st_ctimespec);
    g.st_size = s->st_size;
    g.st_blocks = s->st_blocks;
    g.st_blksize = s->st_blksize;
    g.st_flags = s->st_flags;
    g.st_gen = s->st_gen;
    memcpy(g2h(address), &g, sizeof(g));
}

static void stat64_out(uint32_t address, const struct stat *s)
{
    struct g_stat64 g;
    memset(&g, 0, sizeof(g));
    g.st_dev = s->st_dev;
    g.st_mode = s->st_mode;
    g.st_nlink = s->st_nlink;
    g.st_ino = s->st_ino;
    g.st_uid = s->st_uid;
    g.st_gid = s->st_gid;
    g.st_rdev = s->st_rdev;
    timespec_out(&g.st_atimespec, s->st_atimespec);
    timespec_out(&g.st_mtimespec, s->st_mtimespec);
    timespec_out(&g.st_ctimespec, s->st_ctimespec);
    timespec_out(&g.st_birthtimespec, s->st_birthtimespec);
    g.st_size = s->st_size;
    g.st_blocks = s->st_blocks;
    g.st_blksize = s->st_blksize;
    g.st_flags = s->st_flags;
    g.st_gen = s->st_gen;
    memcpy(g2h(address), &g, sizeof(g));
}

void s32_stat_out(uint32_t address, const struct stat *s, int wide)
{
    if (wide) stat64_out(address, s);
    else stat_out(address, s);
}

#define STAT_BRIDGE(name, call, out, path)               \
    BRIDGE(name)                                         \
    {                                                    \
        struct stat s;                                   \
        int r = call;                                    \
        if (!r) out(A(c, 1), &s);                        \
        else if (path) s32_note_missing(AS(c, 0));       \
        fail_errno(c, r);                                \
    }

STAT_BRIDGE(b_stat, stat(s32_read_file(AS(c, 0)), &s), stat_out, 1)
STAT_BRIDGE(b_lstat, s32_lstat(s32_read_file(AS(c, 0)), &s), stat_out, 1)
STAT_BRIDGE(b_fstat, fstat((int)A(c, 0), &s), stat_out, 0)
STAT_BRIDGE(b_stat64, stat(s32_read_file(AS(c, 0)), &s), stat64_out, 1)
STAT_BRIDGE(b_lstat64, s32_lstat(s32_read_file(AS(c, 0)), &s), stat64_out, 1)
STAT_BRIDGE(b_fstat64, fstat((int)A(c, 0), &s), stat64_out, 0)

static void stat_at(struct gcall *c, void (*out)(uint32_t, const struct stat *))
{
    struct stat s;
    int r = fstatat((int)A(c, 0), file_at((int)A(c, 0), AS(c, 1), s32_system_file), &s, (int)A(c, 3));
    if (!r) out(A(c, 2), &s);
    fail_errno(c, r);
}
BRIDGE(b_fstatat) { stat_at(c, stat_out); }
BRIDGE(b_fstatat64) { stat_at(c, stat64_out); }

static int statx_call(struct gcall *c, int kind)
{
    struct stat s;
    int r;
    if (!A(c, 2)) {
        r = kind == 2 ? fstat((int)A(c, 0), &s) : kind == 1 ? s32_lstat(s32_read_file(AS(c, 0)), &s) : stat(s32_read_file(AS(c, 0)), &s);
    } else {
        filesec_t fsec = handle_host(A(c, 2));
        if (!fsec) {
            errno = EINVAL;
            r = -1;
        } else {
            r = kind == 2 ? fstatx_np((int)A(c, 0), &s, fsec) : kind == 1 ? lstatx_np(s32_read_file(AS(c, 0)), &s, fsec)
                                                                         : statx_np(s32_read_file(AS(c, 0)), &s, fsec);
        }
    }
    if (!r) stat64_out(A(c, 1), &s);
    return fail_errno(c, r);
}

BRIDGE(b_statx64_np) { statx_call(c, 0); }
BRIDGE(b_lstatx64_np) { statx_call(c, 1); }
BRIDGE(b_fstatx64_np) { statx_call(c, 2); }

_Static_assert(sizeof(struct statfs) == 2168, "the host statfs is the i386 statfs64 layout");

static uint32_t mount_buffer;
static int mount_capacity;
static pthread_mutex_t mount_lock = PTHREAD_MUTEX_INITIALIZER;

BRIDGE(b_getmntinfo64)
{
    int flags = (int)A(c, 1);
    pthread_mutex_lock(&mount_lock);
    int count = getfsstat(NULL, 0, flags);
    while (count >= 0) {
        if (count + 1 > mount_capacity) {
            uint32_t grown = gmalloc((size_t)(count + 1) * sizeof(struct statfs));
            if (!grown) {
                errno = ENOMEM;
                count = -1;
                break;
            }
            if (mount_buffer) gfree(mount_buffer);
            mount_buffer = grown;
            mount_capacity = count + 1;
        }
        count = getfsstat(g2h(mount_buffer), mount_capacity * (int)sizeof(struct statfs), flags);
        if (count < mount_capacity) break;
    }
    if (count < 0) {
        guest_set_errno(errno);
        count = 0;
    } else if (A(c, 0)) {
        gw32(A(c, 0), mount_buffer);
    }
    pthread_mutex_unlock(&mount_lock);
    R32(c, (uint32_t)count);
}

BRIDGE(b_getmntinfo_r_np64)
{
    struct statfs *list = NULL;
    const int count = getmntinfo_r_np(&list, (int)A(c, 1));
    if (count > 0) gw32(A(c, 0), gmemdup(list, (size_t)count * sizeof(*list)));
    else guest_set_errno(errno);
    free(list);
    R32(c, (uint32_t)count);
}

BRIDGE(b_profil)
{
    guest_set_errno(EINVAL);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_NoSuchPort) { R32(c, MACH_SEND_INVALID_DEST); }

BRIDGE(b_ledger_create)
{
    R32(c, MACH_SEND_INVALID_DEST);
}

BRIDGE(b_acl_valid_link_np)
{
    guest_set_errno(ENOTSUP);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_longjmperror)
{
    static const char message[] = "longjmp botch\n";
    ssize_t written = write(2, message, sizeof(message) - 1);
    (void)written;
}

BRIDGE(b_pfctlinput) { (void)c; }

BRIDGE(b_safe_gets)
{
    if ((int32_t)A(c, 2) > 0 && A(c, 0)) gw8(A(c, 0), 0);
}

struct guest_dir {
    uint32_t guest;
    struct s32_dir *host;
    uint32_t entry;
};

static struct guest_dir dirs[512];
static pthread_mutex_t dir_lock = PTHREAD_MUTEX_INITIALIZER;

static struct guest_dir *dir_for(uint32_t guest)
{
    for (unsigned k = 0; k < 512; ++k) {
        if (dirs[k].guest == guest && guest) return &dirs[k];
    }
    return NULL;
}

uint32_t s32_dir_adopt(void *opaque)
{
    struct s32_dir *host = opaque;
    s32_lock(&dir_lock);
    for (unsigned k = 0; k < 512; ++k) {
        if (!dirs[k].guest) {
            /* room for the wide entry: one stream can be read both ways */
            dirs[k].guest = gcalloc(1, 64 + sizeof(struct g_dirent64));
            dirs[k].host = host;
            dirs[k].entry = dirs[k].guest + 64;
            gw32(dirs[k].guest, (uint32_t)s32_dirfd(host));
            uint32_t guest = dirs[k].guest;
            s32_unlock(&dir_lock);
            return guest;
        }
    }
    s32_unlock(&dir_lock);
    s32_closedir(host);
    errno = EMFILE;
    return 0;
}

void *s32_dir_host(uint32_t guest)
{
    s32_lock(&dir_lock);
    struct guest_dir *d = dir_for(guest);
    struct s32_dir *host = d ? d->host : NULL;
    s32_unlock(&dir_lock);
    return host;
}

static void give_directory(struct gcall *c, struct s32_dir *host)
{
    if (!host) {
        guest_set_errno(errno);
        R32(c, 0);
        return;
    }
    uint32_t guest = s32_dir_adopt(host);
    if (!guest) guest_set_errno(errno);
    R32(c, guest);
}
BRIDGE(b_opendir)
{
    struct s32_dir *host = s32_opendir(s32_system_file(AS(c, 0)));
    if (!host) s32_note_closed(AS(c, 0));
    give_directory(c, host);
}
BRIDGE(b_fdopendir) { give_directory(c, s32_fdopendir((int)A(c, 0))); }

static void read_dir(struct gcall *c, int wide)
{
    s32_lock(&dir_lock);
    struct guest_dir *d = dir_for(A(c, 0));
    s32_unlock(&dir_lock);
    if (!d) {
        guest_set_errno(EBADF);
        R32(c, 0);
        return;
    }
    const struct dirent *e = s32_readdir(d->host);
    if (!e) {
        R32(c, 0);
        return;
    }
    s32_fill_dirent(d->entry, e, wide);
    R32(c, d->entry);
}

BRIDGE(b_readdir) { read_dir(c, 0); }
BRIDGE(b_readdir64) { read_dir(c, 1); }
BRIDGE(b_closedir)
{
    s32_lock(&dir_lock);
    struct guest_dir *d = dir_for(A(c, 0));
    if (!d) {
        s32_unlock(&dir_lock);
        R32(c, (uint32_t)-1);
        return;
    }
    s32_closedir(d->host);
    gfree(d->guest);
    memset(d, 0, sizeof(*d));
    s32_unlock(&dir_lock);
    R32(c, 0);
}
BRIDGE(b_rewinddir)
{
    struct guest_dir *d = dir_for(A(c, 0));
    if (d) s32_rewinddir(d->host);
}
BRIDGE(b_dirfd)
{
    struct guest_dir *d = dir_for(A(c, 0));
    R32(c, d ? (uint32_t)s32_dirfd(d->host) : (uint32_t)-1);
}

static int put_override(void *out, size_t *length, const void *value, size_t size)
{
    if (out && *length >= size) memcpy(out, value, size);
    *length = size;
    return 1;
}

static const struct {
    const char *name;
    int32_t value;
} x86_numbers[] = {
    {"hw.optional.floatingpoint", 1}, {"hw.optional.mmx", 1},     {"hw.optional.sse", 1},
    {"hw.optional.sse2", 1},          {"hw.optional.sse3", 1},    {"hw.optional.supplementalsse3", 1},
    {"hw.optional.sse4_1", 0},        {"hw.optional.sse4_2", 0},  {"hw.optional.x86_64", 0},
    {"hw.optional.aes", 0},           {"hw.optional.avx1_0", 0},  {"hw.optional.avx2_0", 0},
    {"hw.optional.rdrand", 0},        {"hw.optional.f16c", 0},    {"hw.optional.fma", 0},
    {"machdep.cpu.family", 6},        {"machdep.cpu.model", 15},  {"machdep.cpu.stepping", 11},
    {"hw.vectorunit", 1},             {"hw.cpu64bit_capable", 1}, {"hw.cputype", CPU_TYPE_X86},
    {"hw.cpusubtype", CPU_SUBTYPE_486},
    {"machdep.cpu.extfamily", 0},     {"machdep.cpu.extmodel", 0}, {"machdep.cpu.signature", 0x6fb},
    {"hw.cpufamily", S32_CPU_FAMILY},
    {"machdep.cpu.brand", 0},         {"machdep.cpu.max_basic", 1}, {"machdep.cpu.max_ext", (int32_t)0x80000004},
    {"machdep.cpu.cache.linesize", 64}, {"machdep.cpu.cache.L2_associativity", 8}, {"machdep.cpu.cache.size", 4096},
    {"machdep.cpu.microcode_version", 186}, {"machdep.cpu.address_bits.physical", 36},
    {"machdep.cpu.address_bits.virtual", 48}, {"hw.pagesize32", GMEM_PAGE}, {"vm.pagesize", GMEM_PAGE},
    {"sysctl.proc_native", 1},        {"sysctl.proc_cputype", CPU_TYPE_X86},
};

/* what CPUID answers in EDX and ECX */
static const uint32_t x86_feature_bits[2] = {0x1f8bfbfd, 0x201}, x86_extended_bits[2] = {0x00100000, 1};

static int put_cpuid(void *out, size_t *length, uint32_t leaf, const uint32_t emulated[2])
{
    uint32_t bits[2] = {emulated[0], emulated[1]};
#if defined(__x86_64__)
    uint32_t eax, ebx;
    if (cpu_current_kind() == CPU_COMPAT32) __cpuid(leaf, eax, ebx, bits[1], bits[0]);
#else
    (void)leaf;
#endif
    return put_override(out, length, bits, 8);
}

static const char x86_features[] = "FPU DE PSE TSC MSR PAE MCE CX8 APIC SEP MTRR PGE MCA CMOV PAT PSE36 CLFSH MMX "
                                   "FXSR SSE SSE2 SS HTT SSE3 SSSE3";

static const struct {
    const char *name;
    uint64_t value;
} x86_wide_numbers[] = {
    {"hw.tbfrequency", 1000000000},   {"hw.busfrequency", 1066000000}, {"hw.busfrequency_max", 1066000000},
    {"hw.busfrequency_min", 1066000000}, {"hw.pagesize", GMEM_PAGE},   {"hw.cachelinesize", 64},
};

/* what rdtsc counts in a second */
static uint64_t clock_rate(void)
{
    uint64_t hz = INTERP_CLOCK_HZ;
    size_t size = sizeof(hz);
    if (cpu_current_kind() == CPU_COMPAT32 && sysctlbyname("machdep.tsc.frequency", &hz, &size, NULL, 0)) hz = 1000000000;
    return hz;
}

static int put_wide(void *out, size_t *length, uint64_t value)
{
    if (!out || *length < 4 || *length >= 8) return put_override(out, length, &value, 8);
    uint32_t narrow = value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
    memcpy(out, &narrow, 4);
    *length = 4;
    return 1;
}

static int put_text(void *out, size_t *length, const char *text)
{
    size_t size = strlen(text) + 1;
    if (out && *length < size) return 0;
    if (out) memcpy(out, text, size);
    *length = size;
    return 1;
}

static int sysctl_override(const char *name, void *out, size_t *length)
{
    static const uint32_t physical = 0x80000000u, user = 0x68000000u;
    if (!strcmp(name, "hw.physmem")) return put_override(out, length, &physical, 4);
    if (!strcmp(name, "hw.usermem")) return put_override(out, length, &user, 4);
    for (size_t k = 0; k < sizeof(x86_wide_numbers) / sizeof(x86_wide_numbers[0]); ++k) {
        if (strcmp(name, x86_wide_numbers[k].name)) continue;
        return put_wide(out, length, x86_wide_numbers[k].value);
    }
    if (!strncmp(name, "hw.cpufrequency", 15) || !strcmp(name, "machdep.tsc.frequency")) return put_wide(out, length, clock_rate());
    for (size_t k = 0; k < sizeof(x86_numbers) / sizeof(x86_numbers[0]); ++k) {
        if (!strcmp(name, x86_numbers[k].name)) return put_override(out, length, &x86_numbers[k].value, 4);
    }
    if (!strcmp(name, "machdep.cpu.vendor")) return put_override(out, length, "GenuineIntel", 13);
    if (!strcmp(name, "machdep.cpu.features")) return put_override(out, length, x86_features, sizeof(x86_features));
    if (!strcmp(name, "machdep.cpu.extfeatures")) return put_text(out, length, "XD LAHF");
    if (!strcmp(name, "machdep.cpu.feature_bits")) return put_cpuid(out, length, 1, x86_feature_bits);
    if (!strcmp(name, "machdep.cpu.extfeature_bits")) return put_cpuid(out, length, 0x80000001, x86_extended_bits);
    if (!strcmp(name, "kern.usrstack")) {
        const uint32_t top = gthread_main_stack_high();
        return put_override(out, length, &top, 4);
    }
    if (!strcmp(name, "hw.machine")) {
        static const char machine[] = "i386";
        if (out && *length >= sizeof(machine)) memcpy(out, machine, sizeof(machine));
        *length = sizeof(machine);
        return 1;
    }
    if (!strcmp(name, "sysctl.proc_translated")) {
        if (out && *length >= 4) memset(out, 0, 4);
        *length = 4;
        return 1;
    }
    if (!strcmp(name, "kern.osrelease")) return put_text(out, length, reported_release()->darwin);
    if (!strcmp(name, "kern.osversion")) return put_text(out, length, reported_release()->build);
    if (!strcmp(name, "kern.osproductversion")) {
        char text[32];
        snprintf(text, sizeof(text), "10.%d.%d", reported_release()->minor, reported_release()->bugfix);
        return put_text(out, length, text);
    }
    if (!strcmp(name, "kern.version")) {
        char text[256];
        kernel_version(text, sizeof(text));
        return put_text(out, length, text);
    }
    return 0;
}

/* structures with members as wide as a pointer, and counts of the host's pages */
static size_t narrow_sysctl(const char *name, uint8_t *value, size_t length)
{
    if ((!strcmp(name, "kern.boottime") || !strcmp(name, "kern.sleeptime") || !strcmp(name, "kern.waketime")) &&
        length == sizeof(struct timeval)) {
        struct timeval tv;
        memcpy(&tv, value, sizeof(tv));
        struct g_timeval g = {(int32_t)tv.tv_sec, (int32_t)tv.tv_usec};
        memcpy(value, &g, sizeof(g));
        return sizeof(g);
    }
    if (!strcmp(name, "vm.loadavg") && length == sizeof(struct loadavg)) {
        struct loadavg load;
        memcpy(&load, value, sizeof(load));
        const uint32_t g[4] = {load.ldavg[0], load.ldavg[1], load.ldavg[2], (uint32_t)load.fscale};
        memcpy(value, g, sizeof(g));
        return sizeof(g);
    }
    if (!strcmp(name, "vm.swapusage") && length == sizeof(struct xsw_usage)) {
        const uint32_t page = GMEM_PAGE;
        memcpy(value + offsetof(struct xsw_usage, xsu_pagesize), &page, sizeof(page));
    }
    if (!strncmp(name, "vm.page_", 8) && !strcmp(name + strlen(name) - 6, "_count") && length == 4) {
        uint32_t pages;
        memcpy(&pages, value, sizeof(pages));
        pages *= (uint32_t)(vm_kernel_page_size / GMEM_PAGE);
        memcpy(value, &pages, sizeof(pages));
    }
    return length;
}

/* names only this processor has get a number that the system does not use */
enum { MADE_UP_MIB = 0x5332 };
static const char *made_up_names[64];
static pthread_mutex_t made_up_lock = PTHREAD_MUTEX_INITIALIZER;

int s32_sysctlnametomib(const char *name, int *mib, size_t *size)
{
    size_t length = 0;
    if (!sysctlnametomib(name, mib, size)) return 0;
    if (errno != ENOENT || *size < 2 || !sysctl_override(name, NULL, &length)) return -1;
    int r = -1;
    pthread_mutex_lock(&made_up_lock);
    for (int k = 0; k < 64 && r; ++k) {
        if (made_up_names[k] && strcmp(made_up_names[k], name)) continue;
        if (!made_up_names[k]) made_up_names[k] = strdup(name);
        mib[0] = MADE_UP_MIB;
        mib[1] = k;
        *size = 2;
        r = 0;
    }
    pthread_mutex_unlock(&made_up_lock);
    if (r) errno = ENOENT;
    return r;
}

static const char *mib_name(const int *mib, unsigned length, char *name, size_t size)
{
    if (length == 2 && mib[0] == MADE_UP_MIB) return mib[1] >= 0 && mib[1] < 64 ? made_up_names[mib[1]] : NULL;
    int query[CTL_MAXNAME + 2] = {0, 1};
    if (!length || length > CTL_MAXNAME - 2) return NULL;
    memcpy(query + 2, mib, length * sizeof(*mib));
    if (sysctl(query, length + 2, name, &size, NULL, 0) != 0) return NULL;
    char *old = strstr(name, "_compat");
    if (old && !old[7] && mib[0] == CTL_HW) *old = 0;
    return name;
}

static size_t append_strings(uint8_t **at, uint32_t list)
{
    size_t total = 0;
    for (uint32_t s; list && (s = gr32(list)); list += 4) {
        const size_t n = strlen(g2h(s)) + 1;
        if (*at) {
            memcpy(*at, g2h(s), n);
            *at += n;
        }
        total += n;
    }
    return total;
}

/* the kernel would show how the runtime was started */
static int program_arguments(int counted, uint32_t old_guest, uint32_t old_length_guest)
{
    const char *path = loader_process.executable_path ? loader_process.executable_path : "";
    const size_t head = counted ? 4 : 0, name = (strlen(path) + 1 + 3) & ~(size_t)3;
    uint8_t *none = NULL;
    size_t total = head + name + append_strings(&none, loader_process.argv) + append_strings(&none, loader_process.envp) +
                   append_strings(&none, loader_process.apple);
    if (!old_length_guest) {
        errno = EFAULT;
        return -1;
    }
    if (old_guest) {
        uint8_t *all = calloc(1, total), *at = all + head + name;
        if (counted) memcpy(all, &loader_process.argc, 4);
        strcpy((char *)all + head, path);
        append_strings(&at, loader_process.argv);
        append_strings(&at, loader_process.envp);
        append_strings(&at, loader_process.apple);
        if (total > gr32(old_length_guest)) total = gr32(old_length_guest);
        memcpy(g2h(old_guest), all, total);
        free(all);
    }
    gw32(old_length_guest, (uint32_t)total);
    return 0;
}

static int guest_sysctl_value(const char *name, int *mib, unsigned mib_length, uint32_t old_guest,
                              uint32_t old_length_guest, void *new_value, size_t new_length)
{
    size_t guest_length = old_length_guest ? gr32(old_length_guest) : 0;
    void *out = old_guest ? g2h(old_guest) : NULL;
    uint8_t answer[512], *buffer = answer;
    size_t host_length = sizeof(answer);
    int r = 0, known = name && sysctl_override(name, answer, &host_length);
    if (!known) {
        /* not every number has a name that the system takes */
        host_length = 0;
        r = mib_length ? sysctl(mib, mib_length, NULL, &host_length, NULL, 0) : sysctlbyname(name, NULL, &host_length, NULL, 0);
        if (r != 0) return r;
        size_t capacity = host_length > guest_length ? host_length : guest_length;
        if (capacity < 16) capacity = 16;
        buffer = calloc(1, capacity);
        host_length = capacity;
        r = mib_length ? sysctl(mib, mib_length, out ? buffer : NULL, &host_length, new_value, new_length) :
                         sysctlbyname(name, out ? buffer : NULL, &host_length, new_value, new_length);
        if (r == 0 && name) host_length = narrow_sysctl(name, buffer, host_length);
    }
    if (r == 0) {
        if (out && guest_length == 4 && host_length == 8) {
            uint64_t wide;
            memcpy(&wide, buffer, 8);
            uint32_t narrow = wide > UINT32_MAX ? UINT32_MAX : (uint32_t)wide;
            memcpy(buffer, &narrow, 4);
            host_length = 4;
        }
        if (out && host_length <= guest_length) {
            memcpy(out, buffer, host_length);
        } else if (out) {
            host_length = known ? 0 : guest_length;
            errno = ENOMEM;
            r = known ? -1 : mib_length ? sysctl(mib, mib_length, out, &host_length, NULL, 0) : sysctlbyname(name, out, &host_length, NULL, 0);
        }
        if (old_length_guest) gw32(old_length_guest, (uint32_t)host_length);
    }
    if (buffer != answer) free(buffer);
    return r;
}

BRIDGE(b_sysctlbyname)
{
    int r = guest_sysctl_value(AS(c, 0), NULL, 0, A(c, 1), A(c, 2), AP(c, 3), A(c, 4));
    fail_errno(c, r);
}

enum { GUEST_KINFO_PROC_SIZE = 492 };

static void put32(uint8_t *out, size_t at, uint32_t value) { memcpy(out + at, &value, 4); }
static void put16(uint8_t *out, size_t at, uint16_t value) { memcpy(out + at, &value, 2); }

/* What a program of 10.6 could see of today's flags. Some mean something else now, and many programs that are opened from the
   Finder or the Dock have P_CONTINUED, which only one that had been stopped had then: a debugger does that. */
static uint32_t process_flags(const struct extern_proc *p)
{
    static const uint32_t unknown = P_CONTINUED | P_DISABLE_ASLR | P_TRANSLATED | P_DELAYIDLESLEEP | P_RESV6 | P_RESV7 | P_RESV9 |
                                    P_ADOPTPERSONA | P_RESV11;
    uint32_t flags = (uint32_t)p->p_flag & ~unknown;
    return p->p_pid == getpid() ? flags & ~(uint32_t)P_LP64 : flags;
}

static void guest_kinfo_proc(uint8_t *out, const struct kinfo_proc *kp)
{
    memset(out, 0, GUEST_KINFO_PROC_SIZE);
    const struct extern_proc *p = &kp->kp_proc;
    const struct eproc *e = &kp->kp_eproc;
    put32(out, 0, (uint32_t)p->p_un.__p_starttime.tv_sec);
    put32(out, 4, (uint32_t)p->p_un.__p_starttime.tv_usec);
    put32(out, 16, process_flags(p));
    out[20] = (uint8_t)p->p_stat;
    put32(out, 24, (uint32_t)p->p_pid);
    put32(out, 28, (uint32_t)p->p_oppid);
    out[160] = p->p_priority;
    out[162] = (uint8_t)p->p_nice;
    memcpy(out + 163, p->p_comm, 17);
    put32(out, 280, e->e_pcred.p_ruid);
    put32(out, 284, e->e_pcred.p_svuid);
    put32(out, 288, e->e_pcred.p_rgid);
    put32(out, 292, e->e_pcred.p_svgid);
    put32(out, 304, e->e_ucred.cr_uid);
    int groups = e->e_ucred.cr_ngroups < 16 ? e->e_ucred.cr_ngroups : 16;
    put16(out, 308, (uint16_t)groups);
    for (int k = 0; k < groups; ++k) put32(out, 312 + 4 * (size_t)k, e->e_ucred.cr_groups[k]);
    put32(out, 416, (uint32_t)e->e_ppid);
    put32(out, 420, (uint32_t)e->e_pgid);
    put16(out, 424, (uint16_t)e->e_jobc);
    put32(out, 428, (uint32_t)e->e_tdev);
    put32(out, 432, (uint32_t)e->e_tpgid);
    put32(out, 460, (uint32_t)e->e_flag);
    memcpy(out + 464, e->e_login, 12);
}

static int guest_kern_proc(int *mib, unsigned length, uint32_t old_guest, uint32_t old_length_guest)
{
    size_t host_length = 0;
    if (sysctl(mib, length, NULL, &host_length, NULL, 0) != 0) return -1;
    size_t count = host_length / sizeof(struct kinfo_proc);
    if (!old_guest) {
        if (old_length_guest) gw32(old_length_guest, (uint32_t)((count + 5) * GUEST_KINFO_PROC_SIZE));
        return 0;
    }
    if (!old_length_guest) {
        errno = EINVAL;
        return -1;
    }
    struct kinfo_proc *procs = calloc(count ? count : 1, sizeof(*procs));
    size_t got = (count ? count : 1) * sizeof(*procs);
    if (sysctl(mib, length, procs, &got, NULL, 0) != 0 && errno != ENOMEM) {
        free(procs);
        return -1;
    }
    count = got / sizeof(*procs);
    size_t fits = gr32(old_length_guest) / GUEST_KINFO_PROC_SIZE, n = count < fits ? count : fits;
    for (size_t k = 0; k < n; ++k) guest_kinfo_proc(g2h(old_guest + (uint32_t)(k * GUEST_KINFO_PROC_SIZE)), &procs[k]);
    free(procs);
    if (n < count) {
        gw32(old_length_guest, (uint32_t)(count * GUEST_KINFO_PROC_SIZE));
        errno = ENOMEM;
        return -1;
    }
    gw32(old_length_guest, (uint32_t)(n * GUEST_KINFO_PROC_SIZE));
    return 0;
}

BRIDGE(b_sysctl)
{
    unsigned length = A(c, 1);
    int mib[CTL_MAXNAME];
    if (length > CTL_MAXNAME) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    for (unsigned k = 0; k < length; ++k) mib[k] = (int)gr32(A(c, 0) + 4 * k);
    if (length >= 3 && mib[0] == CTL_KERN && mib[1] == KERN_PROC && !A(c, 4)) {
        fail_errno(c, guest_kern_proc(mib, length, A(c, 2), A(c, 3)));
        return;
    }
    if (length == 3 && mib[0] == CTL_KERN && (mib[1] == KERN_PROCARGS2 || mib[1] == KERN_PROCARGS) && mib[2] == getpid()) {
        fail_errno(c, program_arguments(mib[1] == KERN_PROCARGS2, A(c, 2), A(c, 3)));
        return;
    }
    char room[256];
    const char *name = mib_name(mib, length, room, sizeof(room));
    int r = guest_sysctl_value(name, mib, length, A(c, 2), A(c, 3), AP(c, 4), A(c, 5));
    fail_errno(c, r);
}

BRIDGE(b_uname)
{
    struct utsname u;
    int r = uname(&u);
    if (!r) {
        strlcpy(u.machine, "i386", sizeof(u.machine));
        strlcpy(u.release, reported_release()->darwin, sizeof(u.release));
        kernel_version(u.version, sizeof(u.version));
        memcpy(AP(c, 0), &u, sizeof(u));
    }
    fail_errno(c, r);
}
BRIDGE(b_gethostname) { fail_errno(c, gethostname(AP(c, 0), A(c, 1))); }

BRIDGE(b_ptrace)
{
    if ((int)A(c, 0) == PT_DENY_ATTACH || (int)A(c, 0) == PT_TRACE_ME) {
        R32(c, 0);
        return;
    }
    guest_set_errno(EPERM);
    R32(c, (uint32_t)-1);
}

BRIDGE(b_gethostuuid)
{
    struct timespec wait = {0, 0};
    if (A(c, 1)) {
        wait.tv_sec = (int32_t)gr32(A(c, 1));
        wait.tv_nsec = (int32_t)gr32(A(c, 1) + 4);
    }
    fail_errno(c, gethostuuid(AP(c, 0), &wait));
}

BRIDGE(b_getpid) { R32(c, (uint32_t)getpid()); }
BRIDGE(b_getppid) { R32(c, (uint32_t)getppid()); }
BRIDGE(b_getuid) { R32(c, getuid()); }
BRIDGE(b_geteuid) { R32(c, geteuid()); }
BRIDGE(b_getgid) { R32(c, getgid()); }
BRIDGE(b_getegid) { R32(c, getegid()); }
BRIDGE(b_getdtablesize) { R32(c, (uint32_t)getdtablesize()); }

static _Thread_local uint32_t static_passwd;

static uint32_t passwd_out(const struct passwd *p)
{
    if (!p) return 0;
    if (!static_passwd) static_passwd = gcalloc(1, sizeof(struct g_passwd));
    struct g_passwd g = {gstrdup(p->pw_name), gstrdup(p->pw_passwd), p->pw_uid, p->pw_gid,
                         (int32_t)p->pw_change, gstrdup(p->pw_class), gstrdup(p->pw_gecos),
                         gstrdup(p->pw_dir), gstrdup(p->pw_shell), (int32_t)p->pw_expire};
    memcpy(g2h(static_passwd), &g, sizeof(g));
    return static_passwd;
}

static uid_t started_as;

__attribute__((constructor)) static void remember_user(void) { started_as = geteuid(); }

/* An installer that runs as root becomes the user for a moment to ask for the user's folders. */
const char *s32_home(void)
{
    uid_t user = geteuid();
    struct passwd *record = user == started_as ? NULL : getpwuid(user ? user : getuid());
    return record && record->pw_dir ? record->pw_dir : getenv("HOME");
}

BRIDGE(b_getpwuid) { R32(c, passwd_out(getpwuid(A(c, 0)))); }
BRIDGE(b_getpwnam) { R32(c, passwd_out(getpwnam(AS(c, 0)))); }
BRIDGE(b_getlogin)
{
    static uint32_t login;
    const char *name = getlogin();
    if (!login && name) login = gstrdup(name);
    R32(c, login);
}

BRIDGE(b_getrlimit)
{
    struct rlimit *limit = AP(c, 1);
    int r = getrlimit((int)A(c, 0), limit);
    if (!r && A(c, 0) == RLIMIT_STACK && limit->rlim_cur < 8u << 20) limit->rlim_cur = 8u << 20;
    fail_errno(c, r);
}
BRIDGE(b_setrlimit)
{
    const struct rlimit *limit = AP(c, 1);
    if (limit && (A(c, 0) & ~_RLIMIT_POSIX_FLAG) == RLIMIT_NOFILE) s32_host_descriptors(limit->rlim_max);
    fail_errno(c, setrlimit((int)A(c, 0), limit));
}
BRIDGE(b_getrusage)
{
    struct rusage u;
    int r = getrusage((int)A(c, 0), &u);
    if (!r) {
        struct g_rusage g;
        g.ru_utime.tv_sec = (int32_t)u.ru_utime.tv_sec;
        g.ru_utime.tv_usec = u.ru_utime.tv_usec;
        g.ru_stime.tv_sec = (int32_t)u.ru_stime.tv_sec;
        g.ru_stime.tv_usec = u.ru_stime.tv_usec;
        const long *fields = &u.ru_maxrss;
        for (int k = 0; k < 14; ++k) g.fields[k] = (int32_t)fields[k];
        memcpy(AP(c, 1), &g, sizeof(g));
    }
    fail_errno(c, r);
}

static int steam_restart_allowed(const char *app)
{
    char path[PATH_MAX];
    const char *tmp = getenv("TMPDIR");
    snprintf(path, sizeof(path), "%s/32Silicon-steam-run-%.*s", tmp && tmp[0] ? tmp : "/tmp", (int)strspn(app, "0123456789"), app);
    struct stat st;
    time_t now = time(NULL);
    if (stat(path, &st) == 0 && now - st.st_mtime < 60) return 0;
    FILE *marker = fopen(path, "w");
    if (marker) fclose(marker);
    return 1;
}

static struct {
    pthread_mutex_t lock;
    char folders[8][PATH_MAX];
    unsigned count;
} attached = {.lock = PTHREAD_MUTEX_INITIALIZER};

static int is_shown(const struct dirent *e) { return e->d_name[0] != '.'; }

static void note_disk(const char *folder, int lists)
{
    char outside[PATH_MAX], names[700] = "";
    struct stat disk, around;
    struct statfs fs;
    struct dirent **items = NULL;
    snprintf(outside, sizeof(outside), "%s", folder);
    char *slash = strrchr(outside, '/');
    if (slash) slash[slash == outside] = 0;
    if (!slash || stat(folder, &disk) != 0 || stat(outside, &around) != 0 || disk.st_dev == around.st_dev) {
        s32_note("no disk is mounted at %s", folder);
        return;
    }
    int count = scandir(folder, &items, is_shown, alphasort);
    if (count < 0) {
        s32_note("the disk at %s can't be read: %s", folder, strerror(errno));
        return;
    }
    for (int k = 0; k < count; ++k) {
        if (k < 16) strlcat(names, k ? ", " : ": ", sizeof(names)), strlcat(names, items[k]->d_name, sizeof(names));
    }
    s32_note("the disk at %s (%s) has %d items%s%s", folder, statfs(folder, &fs) ? "?" : fs.f_fstypename, count, names, count > 16 ? ", ..." : "");
    for (int k = 0; k < count; ++k) {
        const char *end = strrchr(items[k]->d_name, '.');
        if (lists > 0 && end && !strcasecmp(end, ".plist")) s32_host_open()->note_list(folder, items[k]->d_name), --lists;
        free(items[k]);
    }
    free(items);
}

/* A game that misses its data says so in a message, whether its disk is gone, closed or without the file. */
void s32_note_disks(void)
{
    pthread_mutex_lock(&attached.lock);
    for (unsigned k = 0; k < attached.count; ++k) note_disk(attached.folders[k], 0);
    pthread_mutex_unlock(&attached.lock);
}

static void note_answer(const char *path, const char *folder)
{
    char text[32768];
    const char *name = strrchr(folder, '/');
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, text, sizeof(text) - 1);
    if (fd >= 0) close(fd);
    text[n > 0 ? n : 0] = 0;
    if (!strstr(text, name ? name + 1 : folder)) s32_note("its answer in %s (%zd bytes) doesn't name that folder", path, n);
}

/* Games mount disk images and start helpers this way. */
static void note_command(const char *command)
{
    static _Atomic int noted;
    char folder[PATH_MAX], answer[PATH_MAX];
    if (atomic_fetch_add(&noted, 1) < 20) s32_note("the program ran %s", command);
    if (!s32_attached_disk(command, folder, answer)) return;
    if (answer[0]) note_answer(answer, folder);
    pthread_mutex_lock(&attached.lock);
    unsigned k = 0;
    while (k < attached.count && strcmp(attached.folders[k], folder)) ++k;
    if (k == attached.count && k < sizeof(attached.folders) / sizeof(attached.folders[0])) strcpy(attached.folders[attached.count++], folder);
    note_disk(folder, 2);
    pthread_mutex_unlock(&attached.lock);
}

BRIDGE(b_system)
{
    const char *command = AS(c, 0);
    int opens = command && (!strncmp(command, "open ", 5) || !strncmp(command, "/usr/bin/open ", 14));
    if (opens && s32_headless()) {
        s32_warn("headless: not running %s", command);
        R32(c, 0);
        return;
    }
    if (opens && strstr(command, "steam://run/") && !steam_restart_allowed(strstr(command, "steam://run/") + 12)) {
        s32_warn("not asking Steam to start this game again so soon: %s", command);
        R32(c, 0);
        return;
    }
    char *prepared = s32_shell_command(command);
    int status = system(prepared ? prepared : command);
    free(prepared);
    if (command && WIFEXITED(status) && (WEXITSTATUS(status) == 126 || WEXITSTATUS(status) == 127))
        s32_warn("the shell could not run %s", command);
    else if (command && status)
        s32_record_note("ran %s, which ended with status %d", command, WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status));
    else if (command)
        note_command(command);
    R32(c, (uint32_t)status);
}
BRIDGE(b_fork)
{
    s32_host_before_fork();
    fail_errno(c, fork());
}
BRIDGE(b_waitpid)
{
    int status = 0;
    pid_t r = waitpid((pid_t)A(c, 0), &status, (int)A(c, 2));
    if (r > 0 && A(c, 1)) gw32(A(c, 1), (uint32_t)status);
    fail_errno(c, r);
}

BRIDGE(b_sigemptyset) { gw32(A(c, 0), 0); R32(c, 0); }
BRIDGE(b_sigfillset) { gw32(A(c, 0), 0xffffffffu); R32(c, 0); }
static uint32_t signal_bit(struct gcall *c)
{
    int sig = (int)A(c, 1), known = sig >= 0 && sig <= 32;
    if (!known) guest_set_errno(EINVAL);
    R32(c, known ? 0 : -1);
    return known && sig ? 1u << (sig - 1) : 0;
}
BRIDGE(b_sigaddset)
{
    uint32_t bit = signal_bit(c);
    if (bit) gw32(A(c, 0), gr32(A(c, 0)) | bit);
}
BRIDGE(b_sigdelset)
{
    uint32_t bit = signal_bit(c);
    if (bit) gw32(A(c, 0), gr32(A(c, 0)) & ~bit);
}
BRIDGE(b_sigismember)
{
    uint32_t bit = signal_bit(c);
    if (bit) R32(c, (gr32(A(c, 0)) & bit) != 0);
}

int s32_syslog_masked(uint32_t priority);
BRIDGE(b_syslog)
{
    if (s32_syslog_masked(A(c, 0))) return;
    struct gva va = {c->sp + 12};
    struct s32_buffer text;
    s32_buffer_init(&text);
    s32_format_log(&text, AS(c, 1), &va);
    fprintf(stderr, "%s\n", text.data);
    s32_buffer_free(&text);
}
BRIDGE(b_openlog) { (void)c; }
BRIDGE(b_closelog) { (void)c; }

BRIDGE(b_mach_thread_self) { R32(c, mach_thread_self()); }
BRIDGE(b_mach_host_self) { R32(c, mach_host_self()); }
BRIDGE(b_mach_task_self) { R32(c, mach_task_self()); }
BRIDGE(b_mach_port_deallocate) { R32(c, (uint32_t)mach_port_deallocate(A(c, 0), A(c, 1))); }
BRIDGE(b_semaphore_create)
{
    semaphore_t sem = 0;
    kern_return_t r = semaphore_create(A(c, 0), &sem, (int)A(c, 2), (int)A(c, 3));
    gw32(A(c, 1), sem);
    R32(c, (uint32_t)r);
}
BRIDGE(b_semaphore_destroy) { R32(c, (uint32_t)semaphore_destroy(A(c, 0), A(c, 1))); }
BRIDGE(b_semaphore_signal) { R32(c, (uint32_t)semaphore_signal(A(c, 0))); }
BRIDGE(b_semaphore_signal_all) { R32(c, (uint32_t)s32_semaphore_signal_all(A(c, 0))); }
BRIDGE(b_semaphore_wait) { R32(c, (uint32_t)s32_semaphore_wait(A(c, 0), NULL, NULL)); }
BRIDGE(b_semaphore_timedwait)
{
    mach_timespec_t t = {A(c, 1), (clock_res_t)A(c, 2)};
    R32(c, (uint32_t)s32_semaphore_wait(A(c, 0), NULL, &t));
}
BRIDGE(b_mach_error_string)
{
    R32(c, gstrdup(mach_error_string((mach_error_t)A(c, 0))));
}

BRIDGE(b_dyld_find_unwind_sections)
{
    struct gimage *image = loader_image_at(A(c, 0));
    if (!image) {
        R32(c, 0);
        return;
    }
    const struct gsection *dwarf = loader_section(image, "__TEXT", "__eh_frame");
    const struct gsection *compact = loader_section(image, "__TEXT", "__unwind_info");
    uint32_t info[5] = {image->header, dwarf ? dwarf->addr : 0, dwarf ? dwarf->size : 0,
                        compact ? compact->addr : 0, compact ? compact->size : 0};
    s32_debug("unwind: 0x%08x is in %s, eh_frame 0x%08x+0x%x", A(c, 0), image->path, info[1], info[2]);
    memcpy(AP(c, 1), info, sizeof(info));
    R32(c, 1);
}

BRIDGE(b_keymgr_dwarf2_register_sections) { (void)c; }

static uint32_t keymgr_values[256];
static pthread_mutex_t keymgr_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static _Thread_local uint32_t keymgr_thread_values[256];

enum { KEYMGR_ATEXIT_LIST = 14, ATEXIT_STATUS_WORKING = 16 };

static void keymgr_prime(uint32_t key)
{
    if (key != KEYMGR_ATEXIT_LIST || keymgr_values[key]) return;
    uint32_t list = gcalloc(1, 20);
    gw8(list + 3, ATEXIT_STATUS_WORKING);
    gw32(list + 8, bridge_lookup("___cxa_atexit"));
    gw32(list + 12, bridge_lookup("___cxa_finalize"));
    gw32(list + 16, bridge_lookup("_atexit"));
    keymgr_values[key] = list;
}

BRIDGE(b_keymgr_get_and_lock)
{
    uint32_t key = A(c, 0) & 255;
    pthread_mutex_lock(&keymgr_lock);
    keymgr_prime(key);
    R32(c, keymgr_values[key]);
}
BRIDGE(b_keymgr_get_and_lock_2)
{
    uint32_t key = A(c, 0) & 255;
    pthread_mutex_lock(&keymgr_lock);
    keymgr_prime(key);
    if (A(c, 1)) gw32(A(c, 1), keymgr_values[key]);
    R32(c, 0);
}
BRIDGE(b_keymgr_set_and_unlock)
{
    keymgr_values[A(c, 0) & 255] = A(c, 1);
    pthread_mutex_unlock(&keymgr_lock);
    R32(c, 0);
}
BRIDGE(b_keymgr_unlock) { pthread_mutex_unlock(&keymgr_lock); R32(c, 0); }
BRIDGE(b_keymgr_get_per_thread) { R32(c, keymgr_thread_values[A(c, 0) & 255]); }
BRIDGE(b_keymgr_set_per_thread) { keymgr_thread_values[A(c, 0) & 255] = A(c, 1); R32(c, 0); }

static const struct bridge_def defs[] = {
    BFN("__dyld_find_unwind_sections", b_dyld_find_unwind_sections),
    BFN("___keymgr_dwarf2_register_sections", b_keymgr_dwarf2_register_sections),
    BFN("__keymgr_get_and_lock_processwide_ptr", b_keymgr_get_and_lock),
    BFN("__keymgr_get_and_lock_processwide_ptr_2", b_keymgr_get_and_lock_2),
    BFN("__keymgr_set_and_unlock_processwide_ptr", b_keymgr_set_and_unlock),
    BFN("__keymgr_unlock_processwide_ptr", b_keymgr_unlock),
    BFN("__keymgr_get_per_thread_data", b_keymgr_get_per_thread),
    BFN("__keymgr_set_per_thread_data", b_keymgr_set_per_thread),
    BFN("_exit", b_exit),
    BFN("__exit", b__exit),
    BFN("__Exit", b__exit),
    BFN("_abort", b_abort),
    BFN("___assert_rtn", b_assert_rtn),
    BFN("___eprintf", b_eprintf),
    BFN("_atexit", b_atexit),
    BFN("___cxa_atexit", b_cxa_atexit),
    BFN("___cxa_finalize", b_cxa_finalize),
    BFN("___stack_chk_fail", b_stack_chk_fail),
    BDATA("___stack_chk_guard", 4, init_stack_guard),
    BDATA("_mach_task_self_", 4, init_task_self),
    BDATA("_bootstrap_port", 4, init_bootstrap_port),
    BDATA("_mach_init_routine", 4, init_nothing),
    BDATA("__cthread_init_routine", 4, init_nothing),
    BDATA("_errno", 4, init_zero),
    BDATA("_NXArgc", 4, init_argc),
    BDATA("_NXArgv", 4, init_argv),
    BDATA("_environ", 4, init_environ),
    BDATA("___progname", 4, init_progname),
    BFN("___error", b_error),
    BFN("__dyld_stub_binding_helper", b_dyld_stub_binding_helper),
    BFN("dyld_stub_binder", b_dyld_stub_binding_helper),
    BFN("__dyld_func_lookup", b_dyld_func_lookup),
    BFN("__dyld_start", b_dyld_start),
    BFN("__dyld_make_delayed_module_initializer_calls", b_dyld_nop),
    BFN("__dyld_call_module_initializers_for_dylib", b_dyld_nop),
    BFN("__dyld_bind_objc_module", b_dyld_nop),
    BFN("__dyld_install_link_edit_symbol_handlers", b_dyld_nop),
    BFN("__dyld_register_binding_handler", b_dyld_nop),
    BFN("__dyld_register_thread_helpers", b_dyld_nop),
    BFN("__dyld_launched_prebound", b_dyld_nop),
    BFN("__dyld_all_twolevel_modules_prebound", b_dyld_nop),
    BFN("__dyld_update_prebinding", b_dyld_nop),
    BFN("__dyld_shared_cache_some_image_overridden", b_dyld_nop),
    BFN("__dyld_fork_prepare", b_dyld_nop),
    BFN("__dyld_fork_parent", b_dyld_nop),
    BFN("__dyld_fork_child", b_dyld_nop),
    BFN("__dyld_fork_child_final", b_dyld_nop),
    BFN("__dyld_moninit", b_dyld_moninit),
    BFN("__dyld_get_all_image_infos", b_dyld_get_all_image_infos),
    BFN("_dyld_register_image_state_change_handler", b_dyld_register_image_state_change_handler),
    BFN("_dyld_image_path_containing_address", b_dyld_image_path_containing_address),
    BFN("__dyld_get_image_slide", b_dyld_get_image_slide),
    BFN("__dyld_link_module", b_dyld_link_module),
    BFN("__dyld_mod_term_funcs", b_dyld_mod_term_funcs_lookup),
    BFN("__dyld_image_count", b_dyld_image_count),
    BFN("__dyld_present", b_dyld_present),
    BFN("__dyld_get_image_header", b_dyld_get_image_header),
    BFN("_getsectdata", b_getsectdata),
    BFN("_getsectdatafromheader", b_getsectdatafromheader),
    BFN("_getsectiondata", b_getsectiondata),
    BFN("_getsegmentdata", b_getsegmentdata),
    BFN("_getsegbyname", b_getsegbyname),
    BFN("_getsectbyname", b_getsectbyname),
    BFN("_getsectbynamefromheader", b_getsectbynamefromheader),
    BFN("__dyld_get_image_vmaddr_slide", b_dyld_get_image_vmaddr_slide),
    BFN("__dyld_get_image_name", b_dyld_get_image_name),
    BFN("__dyld_register_func_for_add_image", b_dyld_register_func_for_add_image),
    BFN("__dyld_register_func_for_remove_image", b_dyld_register_func_for_remove_image),
    BFN("__NSGetExecutablePath", b_NSGetExecutablePath),
    BFN("__NSGetArgc", b_NSGetArgc),
    BFN("__NSGetArgv", b_NSGetArgv),
    BFN("__NSGetEnviron", b_NSGetEnviron),
    BFN("__NSGetProgname", b_NSGetProgname),
    BFN("__NSGetMachExecuteHeader", b_NSGetMachExecuteHeader),
    BFN("__dyld_lookup_and_bind", b_dyld_lookup_and_bind),
    BFN("__dyld_lookup_and_bind_fully", b_dyld_lookup_and_bind),
    BFN("__dyld_lookup_and_bind_with_hint", b_dyld_lookup_and_bind_with_hint),
    BFN("__dyld_bind_fully_image_containing_address", b_dyld_image_containing_address),
    BFN("__dyld_image_containing_address", b_dyld_image_containing_address),
    BFN("__dyld_get_image_header_containing_address", b_dyld_get_image_header_containing_address),
    BFN("_NSCreateObjectFileImageFromMemory", b_ns_create_object_file_image_from_memory),
    BFN("_NSCreateObjectFileImageFromFile", b_ns_create_object_file_image_from_file),
    BFN("_NSDestroyObjectFileImage", b_ns_destroy_object_file_image),
    BFN("_NSLinkModule", b_ns_link_module),
    BFN("_NSFindSectionAndOffsetInObjectFileImage", b_ns_find_section_and_offset),
    BFN("_NSHasModInitObjectFileImage", b_ns_has_mod_init),
    BFN("_NSMakePrivateModulePublic", b_dyld_nop),
    BFN("_NSUnLinkModule", b_ns_unlink_module),
    BFN("_NSLookupSymbolInModule", b_ns_lookup_symbol_in_module),
    BFN("_NSAddressOfSymbol", b_ns_address_of_symbol),
    BFN("_NSIsSymbolNameDefined", b_ns_is_symbol_name_defined),
    BFN("_NSIsSymbolNameDefinedWithHint", b_ns_is_symbol_name_defined),
    BFN("_NSLookupAndBindSymbol", b_ns_lookup_and_bind_symbol),
    BFN("_NSLookupAndBindSymbolWithHint", b_ns_lookup_and_bind_symbol),
    BFN("_NSNameOfModule", b_ns_name_of_module),
    BFN("_NSSymbolDefinitionCountInObjectFileImage", b_ns_symbol_definition_count),
    BFN("_NSSymbolDefinitionNameInObjectFileImage", b_ns_symbol_definition_name),
    BFN("_NSSymbolReferenceCountInObjectFileImage", b_ns_symbol_reference_count),
    BFN("_NSSymbolReferenceNameInObjectFileImage", b_ns_symbol_reference_name),
    BFN("_NSIsSymbolDefinedInObjectFileImage", b_ns_is_symbol_defined_in_object_file),
    BFN("_NSGetSectionDataInObjectFileImage", b_ns_get_section_data),
    BFN("_NSAddLibrary", b_ns_add_library),
    BFN("_NSAddLibraryWithSearching", b_ns_add_library),
    BFN("_NSInstallLinkEditErrorHandlers", b_ns_install_link_edit_error_handlers),
    BFN("_NSVersionOfLinkTimeLibrary", b_ns_version_of_link_time_library),
    BFN("_NSVersionOfRunTimeLibrary", b_ns_version_of_run_time_library),
    BFN("_NSNameOfSymbol", b_ns_name_of_symbol),
    BFN("_getsectdatafromFramework", b_getsectdatafromFramework),
    BFN("_NSLibraryNameForModule", b_ns_name_of_module),
    BFN("_NSAddImage", b_ns_add_image),
    BFN("_NSLinkEditError", b_ns_link_edit_error),
    BFN("_NSLookupSymbolInImage", b_ns_lookup_symbol_in_image),
    BFN("_NSIsSymbolNameDefinedInImage", b_ns_is_symbol_name_defined_in_image),
    BFN("_NSModuleForSymbol", b_ns_module_for_symbol),
    BFN("_time", b_time),
    BFN("_gettimeofday", b_gettimeofday),
    BFN("_clock", b_clock_legacy),
    BFN("_clock$UNIX2003", b_clock),
    BFN("_clock_gettime", b_clock_gettime),
    BFN("_clock_getres", b_clock_getres),
    BFN("_mach_absolute_time", b_mach_absolute_time),
    BFN("_mach_timebase_info", b_mach_timebase_info),
    BFN("_mach_wait_until", b_mach_wait_until),
    BFN("_usleep", b_usleep),
    BFN("_sleep", b_sleep),
    BFN("_nanosleep", b_nanosleep),
    BFN("_localtime", b_localtime),
    BFN("_gmtime", b_gmtime),
    BFN("_localtime_r", b_localtime_r),
    BFN("_gmtime_r", b_gmtime_r),
    BFN("_mktime", b_mktime),
    BFN("_timegm", b_timegm),
    BFN("_strftime", b_strftime),
    BFN("_difftime", b_difftime),
    BFN("_ctime", b_ctime),
    BFN("_asctime", b_asctime),
    BFN("_tzset", b_tzset),
    BDATA("_tzname", 8, init_tzname),
    BDATA("_timezone$UNIX2003", 4, init_timezone),
    BDATA("_daylight", 4, init_daylight),
    BDATA("_vm_page_size", 4, init_page_size),
    BDATA("_vm_page_mask", 4, init_page_mask),
    BDATA("_vm_page_shift", 4, init_page_shift),
    BDATA("_in6addr_any", 16, init_in6addr_any),
    BDATA("_in6addr_loopback", 16, init_in6addr_loopback),
    BDATA("_in6addr_nodelocal_allnodes", 16, init_in6addr_nodelocal_allnodes),
    BDATA("_in6addr_linklocal_allnodes", 16, init_in6addr_linklocal_allnodes),
    BDATA("_in6addr_linklocal_allrouters", 16, init_in6addr_linklocal_allrouters),
    BDATA("_h_errno", 4, init_zero),
    BDATA("_malloc_logger", 4, init_zero),
    BFN("_open", b_open),
    BFN("_openat", b_openat),
    BFN("_close", b_close),
    BFN("_read", b_read),
    BFN("_write", b_write),
    BFN("_pread", b_pread),
    BFN("_pwrite", b_pwrite),
    BFN("_lseek", b_lseek),
    BFN("_ftruncate", b_ftruncate),
    BFN("_truncate", b_truncate),
    BFN("_fsync", b_fsync),
    BFN("_dup", b_dup),
    BFN("_dup2", b_dup2),
    BFN("_pipe", b_pipe),
    BFN("_isatty", b_isatty),
    BFN("_access", b_access),
    BFN("_unlink", b_unlink),
    BFN("_rmdir", b_rmdir),
    BFN("_mkdir", b_mkdir),
    BFN("_chdir", b_chdir),
    BFN("_fchdir", b_fchdir),
    BFN("_chmod", b_chmod),
    BFN("_fchmod", b_fchmod),
    BFN("_umask", b_umask),
    BFN("_symlink", b_symlink),
    BFN("_link", b_link),
    BFN("_readlink", b_readlink),
    BFN("_getcwd", b_getcwd),
    BFN("_realpath", b_realpath),
    BFN("_getpagesize", b_getpagesize),
    BFN("_sysconf", b_sysconf),
    BFN("_fcntl", b_fcntl),
    BFN("_ioctl", b_ioctl),
    BFN("_select", b_select),
    BFN("___darwin_check_fd_set_overflow", b_check_fd_set),
    BFN("_poll", b_poll),
    BFN("_writev", b_writev),
    BFN("_readv", b_readv),
    BFN("_stat", b_stat),
    BFN("_lstat", b_lstat),
    BFN("_fstat", b_fstat),
    BFN("_stat$INODE64", b_stat64),
    BFN("_lstat$INODE64", b_lstat64),
    BFN("_fstat$INODE64", b_fstat64),
    BFN("_fstatat", b_fstatat),
    BFN("_fstatat$INODE64", b_fstatat64),
    BFN("_stat64", b_stat64),
    BFN("_statx64_np", b_statx64_np),
    BFN("_lstatx64_np", b_lstatx64_np),
    BFN("_fstatx64_np", b_fstatx64_np),
    BFN("_getmntinfo64", b_getmntinfo64),
    BFN("_getmntinfo$INODE64", b_getmntinfo64),
    BFN("_getmntinfo_r_np$INODE64", b_getmntinfo_r_np64),
    BFN("_statx_np$INODE64", b_statx64_np),
    BFN("_lstatx_np$INODE64", b_lstatx64_np),
    BFN("_fstatx_np$INODE64", b_fstatx64_np),
    BFN("_profil", b_profil),
    BFN("_add_profil", b_profil),
    BFN("_lock_acquire", b_NoSuchPort),
    BFN("_lock_release", b_NoSuchPort),
    BFN("_lock_try", b_NoSuchPort),
    BFN("_lock_make_stable", b_NoSuchPort),
    BFN("_lock_handoff", b_NoSuchPort),
    BFN("_lock_handoff_accept", b_NoSuchPort),
    BFN("_ledger_create", b_ledger_create),
    BFN("_ledger_read", b_NoSuchPort),
    BFN("_ledger_terminate", b_NoSuchPort),
    BFN("_ledger_transfer", b_NoSuchPort),
    BFN("_acl_valid_link_np", b_acl_valid_link_np),
    BFN("_longjmperror", b_longjmperror),
    BFN("_pfctlinput", b_pfctlinput),
    BFN("_safe_gets", b_safe_gets),
    BFN("_lstat64", b_lstat64),
    BFN("_fstat64", b_fstat64),
    BFN("_opendir", b_opendir),
    BFN("_opendir$INODE64", b_opendir),
    BFN("_fdopendir", b_fdopendir),
    BFN("_fdopendir$INODE64", b_fdopendir),
    BFN("_readdir", b_readdir),
    BFN("_readdir$INODE64", b_readdir64),
    BFN("_closedir", b_closedir),
    BFN("_rewinddir", b_rewinddir),
    BFN("_rewinddir$INODE64", b_rewinddir),
    BFN("_dirfd", b_dirfd),
    BFN("_sysctl", b_sysctl),
    BFN("_sysctlbyname", b_sysctlbyname),
    BFN("_uname", b_uname),
    BFN("_gethostname", b_gethostname),
    BFN("_getpid", b_getpid),
    BFN("_getppid", b_getppid),
    BFN("_getuid", b_getuid),
    BFN("_geteuid", b_geteuid),
    BFN("_getgid", b_getgid),
    BFN("_getegid", b_getegid),
    BFN("_getdtablesize", b_getdtablesize),
    BFN("_getpwuid", b_getpwuid),
    BFN("_getpwnam", b_getpwnam),
    BFN("_getlogin", b_getlogin),
    BFN("_getrlimit", b_getrlimit),
    BFN("_setrlimit", b_setrlimit),
    BFN("_getrusage", b_getrusage),
    BFN("_system", b_system),
    BFN("_fork", b_fork),
    BFN("_waitpid", b_waitpid),
    BFN("_gethostuuid", b_gethostuuid),
    BFN("_ptrace", b_ptrace),
    BFN("_sigemptyset", b_sigemptyset),
    BFN("_sigfillset", b_sigfillset),
    BFN("_sigaddset", b_sigaddset),
    BFN("_sigdelset", b_sigdelset),
    BFN("_sigismember", b_sigismember),
    BFN("_syslog", b_syslog),
    BFN("_openlog", b_openlog),
    BFN("_closelog", b_closelog),
    BFN("_mach_thread_self", b_mach_thread_self),
    BFN("_mach_host_self", b_mach_host_self),
    BFN("_mach_task_self", b_mach_task_self),
    BFN("_mach_port_deallocate", b_mach_port_deallocate),
    BFN("_semaphore_create", b_semaphore_create),
    BFN("_semaphore_destroy", b_semaphore_destroy),
    BFN("_semaphore_signal", b_semaphore_signal),
    BFN("_semaphore_signal_all", b_semaphore_signal_all),
    BFN("_semaphore_wait", b_semaphore_wait),
    BFN("_semaphore_timedwait", b_semaphore_timedwait),
    BFN("_mach_error_string", b_mach_error_string),
};

void bridge_system_register(void)
{
    s32_fork_lock(&exit_lock, 1);
    s32_fork_lock(&dir_lock, 0);
    s32_fork_lock(&keymgr_lock, 1);
    loader_closing_hook = image_closing;
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
