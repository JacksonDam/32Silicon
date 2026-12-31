#include "bridge/bridge.h"
#include "bridge/ls_open.h"
#include "bridge/shown_folder.h"
#include "bridge/window.h"
#include "cpu/cpu.h"
#include "gmem.h"
#include "host.h"
#include "launch.h"
#include "loader/loader.h"
#include "log.h"

#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "footprint.h"
#include "record.h"
#include "fixes/fixes.h"

extern char **environ;

static void usage(void)
{
    fprintf(stderr,
            "usage: 32silicon [--cpu=compat32|interp] [-v] <i386 program or .app> [arguments...]\n"
            "       32silicon --check [--as=<logical program path>] <i386 program or .app>\n"
            "       32silicon --selftest [cases]\n");
}

void launch_log_to_file(const char *title, int helper)
{
    if ((isatty(2) && getenv("TERM")) || getenv("S32_NO_LOG_FILE") || !geteuid()) return; /* root's file would stay in the user's folder */
    const char *home = getenv("HOME");
    char directory[PATH_MAX], path[PATH_MAX];
    const char *parts[] = {"/Library", "/Library/Logs", "/Library/Logs/32Silicon"};
    for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]); ++k) {
        snprintf(directory, sizeof(directory), "%s%s", home ? home : "/tmp", parts[k]);
        mkdir(directory, 0755);
    }
    snprintf(path, sizeof(path), "%s/%s.log", directory, title);
    struct stat out;
    int read_by_another = helper && fstat(1, &out) == 0 && !S_ISCHR(out.st_mode);
    int file = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (file < 0) return;
    dup2(file, 2);
    if (file != 2) close(file);
    setvbuf(stderr, NULL, _IONBF, 0);
    s32_log_opened(path);
    if (read_by_another) return;
    dup2(2, 1);
    setvbuf(stdout, NULL, _IOLBF, 0);
}

/* for a runtime that lacks the library it reads its app with: the app's log bears the name of its folder */
void launch_log_by_name(void)
{
    char path[PATH_MAX];
    uint32_t length = sizeof(path);
    if (s32_log_in_file() || _NSGetExecutablePath(path, &length) != 0) return;
    char *end = strstr(path, ".app/Contents/MacOS/");
    if (!end) return;
    *end = '\0';
    char *title = strrchr(path, '/');
    launch_log_to_file(title ? title + 1 : path, 0);
}

void launch_default_record(const char *title)
{
    const char *home = getenv("HOME");
    if (getenv("S32_RECORD") || !home || !geteuid()) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon", home);
    if (access(path, F_OK) != 0) return;
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon/%s.record.json", home, title);
    setenv("S32_RECORD", path, 1);
}

static int regular_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* The 32-bit program that was moved aside when the runtime took its place. */
int launch_wrapped_image(const char *program, char image[PATH_MAX])
{
    const char *slash = strrchr(program, '/');
    int folder = slash ? (int)(slash - program) : 1;
    const char *dir = slash ? program : ".", *name = slash ? slash + 1 : program;
    if (snprintf(image, PATH_MAX, "%.*s/32Silicon/%s", folder, dir, name) < PATH_MAX && regular_file(image)) return 1;
    return snprintf(image, PATH_MAX, "%.*s/../SharedSupport/32Silicon/Images/%s", folder, dir, name) < PATH_MAX &&
           regular_file(image);
}

int launch_bare(struct launch *out)
{
    char executable[PATH_MAX], guest[PATH_MAX], title[256];
    uint32_t length = sizeof(executable);
    if (_NSGetExecutablePath(executable, &length) != 0) return 0;
    char *slash = strrchr(executable, '/');
    if (!slash) return 0;
    *slash = '\0';
    snprintf(guest, sizeof(guest), "%s/32Silicon/%s", executable, slash + 1);
    if (access(guest, F_OK) != 0) return 0;
    const char *folder = strrchr(executable, '/');
    snprintf(title, sizeof(title), "%s", folder ? folder + 1 : slash + 1);
    for (char *p = title; *p; ++p)
        if (*p == '/') *p = '-';
    *slash = '/';
    out->helper = strstr(executable, ".app/Contents/") != NULL;
    launch_log_to_file(title, out->helper);
    s32_log_init();
    launch_default_record(title);
    out->program = strdup(guest);
    s32_show_folder(executable, sizeof(executable));
    out->logical = strdup(executable);
    return 1;
}

static int in_bundle(void)
{
    char executable[PATH_MAX], resolved[PATH_MAX];
    uint32_t length = sizeof(executable);
    if (_NSGetExecutablePath(executable, &length) != 0) return 1;
    return strstr(executable, "/Contents/MacOS/") || (realpath(executable, resolved) && strstr(resolved, "/Contents/MacOS/"));
}

/* A start script that the app patched runs 32Silicon/32Silicon with the game's own program as the first argument. */
static int from_start_script(void)
{
    char folder[PATH_MAX];
    uint32_t length = sizeof(folder);
    if (_NSGetExecutablePath(folder, &length) != 0) return 0;
    for (int k = 0; k < 2; ++k) {
        char *slash = strrchr(folder, '/');
        if (!slash || strcmp(slash, "/32Silicon")) return 0;
        *slash = '\0';
    }
    const char *title = strrchr(folder, '/');
    if (!title || !title[1]) return 0;
    launch_log_to_file(title + 1, 0);
    s32_log_init();
    launch_default_record(title + 1);
    return 1;
}

static int launcher_mode(struct launch *out)
{
    int result = in_bundle() ? s32_host_open()->launch(out) : -1;
    return result >= 0 ? result : launch_bare(out);
}

/* An app whose Info.plist no longer names the program: an update or a repair of the game put its files back. */
static int not_patched_whole(void)
{
    static const char why[] = "the app does not say any more which program 32Silicon is to run. Patch or export the app again";
    char path[PATH_MAX];
    uint32_t length = sizeof(path);
    if (_NSGetExecutablePath(path, &length) != 0 || !strstr(path, ".app/Contents/MacOS/")) return 0;
    launch_log_by_name();
    s32_error("%s", why);
    s32_host_open()->not_loaded(why);
    return 1;
}

static int is_script(const char *path)
{
    char magic[2] = {0};
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, magic, 2);
    close(fd);
    return n == 2 && magic[0] == '#' && magic[1] == '!';
}

static int run_script(const char *script, int argc, char **argv)
{
    char bundle[PATH_MAX];
    snprintf(bundle, sizeof(bundle), "%s", script);
    char *contents = NULL;
    for (char *found = strstr(bundle, "/Contents/MacOS/"); found; found = strstr(found + 1, "/Contents/MacOS/"))
        contents = found;
    if (contents) *contents = '\0';
    int prepared = contents && s32_host_open()->script_prepared(bundle);
    if (!prepared) {
        s32_error("%s is a script, and the 32-bit programs it starts have not been prepared; export the app with "
                  "the 32Silicon app to run it", script);
        return 66;
    }
    char *script_argv[argc + 1];
    script_argv[0] = (char *)script;
    for (int k = 1; k < argc; ++k) script_argv[k] = argv[k];
    script_argv[argc] = NULL;
    if (s32_log_in_file()) s32_note("running the script %s", script);
    else s32_debug("running the script %s", script);
    fflush(stdout);
    fflush(stderr);
    execv(script, script_argv);
    s32_error("could not run %s: %s", script, strerror(errno));
    return 71;
}

static int is_app(const char *path)
{
    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/') --length;
    return length >= 4 && !strncmp(path + length - 4, ".app", 4);
}

static enum cpu_kind choose_cpu(const char *requested)
{
    if (requested) {
        if (!strcmp(requested, "interp") || !strcmp(requested, "interpreter")) return CPU_INTERP;
        if (!strcmp(requested, "compat32") || !strcmp(requested, "rosetta")) return CPU_COMPAT32;
        s32_fatal("unknown CPU backend '%s' (use compat32 or interp)", requested);
    }
    return cpu_available(CPU_COMPAT32) ? CPU_COMPAT32 : CPU_INTERP;
}

static uint32_t count_strings(uint32_t array)
{
    uint32_t n = 0;
    while (gr32(array + 4 * n)) ++n;
    return n;
}

/* What the initializers left on the stack would be main's uninitialized variables. On a Mac dyld's own frames lie
   between the two, so a program never meets its own leftovers there (Deus Ex stores through such a pointer). */
static void clear_stack_below(uint32_t sp)
{
    enum { CLEARED = 256 * 1024 };
    memset(g2h(sp - CLEARED), 0, CLEARED);
}

static uint32_t kernel_stack(void)
{
    struct gthread *t = gthread_attach();
    uint32_t argc = loader_process.argc;
    uint32_t envc = count_strings(loader_process.envp);
    uint32_t applec = count_strings(loader_process.apple);
    uint32_t words = 1 + (argc + 1) + (envc + 1) + (applec + 1);
    uint32_t sp = (t->stack_high - 512 - words * 4) & ~15u;
    uint32_t p = sp;
    gw32(p, argc);
    p += 4;
    gw32(loader_process.argv_cell, p);
    for (uint32_t k = 0; k <= argc; ++k, p += 4) gw32(p, gr32(loader_process.argv + 4 * k));
    for (uint32_t k = 0; k <= envc; ++k, p += 4) gw32(p, gr32(loader_process.envp + 4 * k));
    for (uint32_t k = 0; k <= applec; ++k, p += 4) gw32(p, gr32(loader_process.apple + 4 * k));
    clear_stack_below(sp);
    return sp;
}

/* Initializers run on the main thread and leave their values below its first frame. Games that read a variable they never
   set got by with what a Mac of the time left there; give them zeros, the same in every start. */
static void clear_used_stack(void)
{
    enum { CLEARED = 0x10000 };
    uint32_t high = gthread_attach()->stack_high;
    memset(g2h(high - CLEARED), 0, CLEARED);
}

static void early_crash(int signal_number)
{
    fprintf(stderr, "32silicon: host signal %d before the guest started\n", signal_number);
    void *frames[48];
    int count = backtrace(frames, 48);
    backtrace_symbols_fd(frames, count, 2);
    signal(signal_number, SIG_DFL);
    raise(signal_number);
}

static void leave_rosetta(char **argv)
{
#if defined(__x86_64__)
    int translated = 0;
    size_t size = sizeof(translated);
    const char *cpu = getenv("S32_CPU");
    if (sysctlbyname("sysctl.proc_translated", &translated, &size, NULL, 0) != 0 || !translated) return;
    if (cpu && strcmp(cpu, "interp")) return;
    char path[PATH_MAX];
    uint32_t length = sizeof(path);
    if (_NSGetExecutablePath(path, &length) != 0) return;
    posix_spawnattr_t attributes;
    if (posix_spawnattr_init(&attributes) != 0) return;
    cpu_type_t native = CPU_TYPE_ARM64;
    size_t count = 0;
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETEXEC);
    posix_spawnattr_setbinpref_np(&attributes, 1, &native, &count);
    extern char **environ;
    posix_spawn(NULL, path, NULL, &attributes, argv, environ);
    posix_spawnattr_destroy(&attributes);
#else
    (void)argv;
#endif
}

/* A program another one started comes with its arguments alone: AppKit reads them before main and opens each that is no
   option as a document. What the runtime needs besides is in the environment. */
static char *take_setting(const char *name)
{
    char *value = getenv(name);
    if (value) value = strdup(value);
    unsetenv(name);
    return value;
}

static void take_dyld_settings(void)
{
    const size_t skip = sizeof(S32_CHILD_DYLD) - 1;
    for (char **item = environ; *item;) {
        const char *equals = strchr(*item, '=');
        if (!equals || strncmp(*item, S32_CHILD_DYLD "DYLD_", skip + 5)) {
            ++item;
            continue;
        }
        char *name = strndup(*item, (size_t)(equals - *item)), *value = take_setting(name);
        setenv(name + skip, value, 1);
        free(name);
        free(value);
        item = environ;
    }
}

/* AppKit opens every file it finds on the process's own command line, so an app's own path must not be there. */
static void start_without_own_path(const char *program, const char *cpu, char **argv)
{
    char own[PATH_MAX];
    uint32_t size = sizeof(own);
    if (_NSGetExecutablePath(own, &size) != 0) return;
    setenv("S32_CHILD_CPU", choose_cpu(cpu) == CPU_COMPAT32 ? "compat32" : "interp", 1);
    setenv("S32_CHILD_PROGRAM", program, 1);
    execv(own, argv);
    unsetenv("S32_CHILD_CPU");
    unsetenv("S32_CHILD_PROGRAM");
}

/* Some launchers put the first option where the program's name belongs, and the game looks for it there. */
static int has_own_name(const char *name)
{
    char own[PATH_MAX];
    uint32_t size = sizeof(own);
    if (!name || !*name || _NSGetExecutablePath(own, &size) != 0) return 1;
    const char *a = strrchr(name, '/'), *b = strrchr(own, '/');
    return !strcmp(a ? a + 1 : name, b ? b + 1 : own);
}

/* Up to 10.8 the Finder gave an app without arguments its process number, and SDL programs look beside the app
   for their data only when they see it. */
static int opened_from_finder(int launched)
{
    const char *setting = getenv("S32_OPENED_FROM_FINDER"), *service = getenv("XPC_SERVICE_NAME");
    int minor, bugfix;
    s32_os_version(&minor, &bugfix);
    if (minor > 8 || !launched) return 0;
    return setting ? atoi(setting) : getppid() == 1 && service && !strncmp(service, "application.", 12);
}

/* a Windows program of Wine's starts others with nothing but the variables of Windows */
static void find_home(void)
{
    struct passwd *user = getenv("HOME") ? NULL : getpwuid(getuid());
    if (user && user->pw_dir) setenv("HOME", user->pw_dir, 1);
}

/* A shell looked for the program in another folder than s32_shell_command did, and it is no i386 program there. */
static int run_other(const char *program, char *name, char **argv)
{
    argv[0] = name;
    execvp(program, argv);
    int error = errno;
    fprintf(stderr, "%s: %s\n", program, strerror(error));
    return error == ENOENT ? 127 : 126;
}

/* dyld makes the path of a program that was started by a relative one absolute */
static char *whole_path(const char *program)
{
    char path[PATH_MAX], folder[PATH_MAX];
    while (!strncmp(program, "./", 2)) program += strspn(program + 1, "/") + 1;
    if (program[0] == '/' || !getcwd(folder, sizeof(folder))) strlcpy(path, program, sizeof(path));
    else snprintf(path, sizeof(path), "%s/%s", strcmp(folder, "/") ? folder : "", program);
    s32_show_folder(path, sizeof(path));
    return strdup(path);
}

int main(int argc, char **argv)
{
    find_home();
    const char *child_cpu = getenv("S32_CHILD_CPU");
    if (!child_cpu || strcmp(child_cpu, "compat32")) leave_rosetta(argv);
    child_cpu = take_setting("S32_CHILD_CPU");
    const char *child_program = take_setting("S32_CHILD_PROGRAM");
    char *child_name = take_setting("S32_CHILD_NAME"); /* NSTask names the runtime itself */
    int child = child_cpu && child_program && argc > 0;
    if (child) take_dyld_settings();
    s32_early_imports();
    signal(SIGSEGV, early_crash);
    signal(SIGBUS, early_crash);
    s32_log_init();
    s32_host_prepare();
    s32_headless();
    s32_muted();
    const char *cpu = child ? child_cpu : getenv("S32_CPU");
    struct launch launch = {0};
    int launched = !child && launcher_mode(&launch);
    int scripted = !child && !launched && from_start_script();
    const char *home = getenv("HOME");
    if (home && home[0]) setenv("CFFIXED_USER_HOME", home, 0);
    int index = child ? 0 : 1, check = 0;
    const char *check_as = NULL;
    for (; !child && !launched && index < argc && argv[index][0] == '-'; ++index) {
        const char *option = argv[index];
        if (!strcmp(option, "--")) {
            ++index;
            break;
        }
        if (!strncmp(option, "--cpu=", 6)) cpu = option + 6;
        else if (!strcmp(option, "-v")) s32_verbose = s32_verbose ? s32_verbose + 1 : 1;
        else if (!strcmp(option, "--check")) check = 1;
        else if (!strncmp(option, "--as=", 5)) check_as = option + 5;
        else if (!strcmp(option, "--selftest")) {
            if (gmem_init() != 0 || cpu_init(choose_cpu(cpu)) != 0) return 71;
            bridge_init();
            return s32_host_open()->selftest(argc - index - 1, argv + index + 1);
        }
        else if (!strcmp(option, "--list-bridges")) {
            if (gmem_init() != 0 || cpu_init(choose_cpu(cpu)) != 0) return 71;
            bridge_init();
            bridge_list(stdout);
            return 0;
        } else if (!strcmp(option, "-h") || !strcmp(option, "--help")) {
            usage();
            return 0;
        } else {
            usage();
            return 64;
        }
    }
    if (!launched && index >= argc) {
        if (not_patched_whole()) return 66;
        usage();
        return 64;
    }
    const char *program = child ? child_program : launched ? launch.program : argv[index];
    char *from_bundle = child || !is_app(program) ? NULL : s32_host_open()->bundle_executable(program);
    if (from_bundle) program = from_bundle;
    if (check) {
        struct stat st;
        int bundle = !from_bundle && stat(program, &st) == 0 && S_ISDIR(st.st_mode);
        return s32_host_open()->check(argv[index], bundle ? NULL : program, check_as, !bundle && is_script(program));
    }
    char image[PATH_MAX];
    if (child && launch_wrapped_image(program, image)) {
        loader_process.executable_path = whole_path(program);
        program = image;
    } else if (child && child_name && !s32_is_guest_program(program)) {
        return run_other(program, child_name, argv);
    }
    if (launch.logical) {
        loader_process.executable_path = launch.logical;
        from_bundle = launch.logical;
    }
    if (launched) --index;
    if (is_script(program)) return run_script(program, argc - index, argv + index);
    if (!child && !launched) {
        if (from_bundle) argv[index] = from_bundle;
        if (scripted || strstr(program, ".app/Contents/MacOS/")) start_without_own_path(program, cpu, argv + index);
    }

    {
        char bundle[PATH_MAX] = "";
        if (from_bundle) {
            snprintf(bundle, sizeof(bundle), "%s", from_bundle);
            char *contents = strstr(bundle, "/Contents/MacOS/");
            if (contents) *contents = '\0';
            else bundle[0] = '\0';
        }
        s32_record_start(program, bundle);
    }
    if (gmem_init() != 0) return 71;
    s32_memory_start();
    if (cpu_init(choose_cpu(cpu)) != 0) return 71;
    bridge_init();
    struct rlimit files;
    if (getrlimit(RLIMIT_NOFILE, &files) == 0) s32_host_descriptors(files.rlim_max);
    fixes_init();
    if (loader_load_main(program) != 0) {
        const char *why = s32_last_error[0] ? s32_last_error : "the program could not be loaded";
        s32_record_not_loaded(why);
        if (launched && !launch.helper) s32_host_open()->not_loaded(why);
        return 66;
    }
    if (s32_host) s32_host->quicktime_prewarm();
    char *guest_argv[argc - index + 2];
    guest_argv[0] = child && child_name ? child_name : (char *)argv[index];
    if (from_bundle && !launch.helper && (!launched || has_own_name(argv[0]))) guest_argv[0] = from_bundle;
    else if (getenv("S32_SHOWN_FOLDER") && guest_argv[0][0] == '/') guest_argv[0] = whole_path(guest_argv[0]);
    for (int k = index + 1; k < argc; ++k) guest_argv[k - index] = argv[k];
    int guest_argc = argc - index;
    char number[32];
    if (guest_argc == 1 && opened_from_finder(launched)) {
        snprintf(number, sizeof(number), "-psn_0_%u", (unsigned)getpid() << 12 | (unsigned)getpid() >> 8);
        guest_argv[guest_argc++] = number;
    }
    guest_argv[guest_argc] = NULL;
    loader_setup_process(guest_argc, guest_argv, environ);
    gthread_attach();
    s32_debug("running %s with: %s", loader_main->path, cpu_name());
    fflush(stdout);

    loader_run_inserted_initializers();
    loader_run_initializers(loader_main);
    clear_used_stack();

    if (loader_main->entry_is_main) {
        const uint32_t args[] = {loader_process.argc, loader_process.argv, loader_process.envp,
                                 loader_process.apple};
        clear_stack_below(gthread_attach()->stack_high);
        uint32_t status = (uint32_t)cpu_call(loader_main->entry, args, 4);
        bridge_guest_exit_from((int)status, S32_MAIN_RETURNED);
    }
    cpu_start(loader_main->entry, kernel_stack());
}
