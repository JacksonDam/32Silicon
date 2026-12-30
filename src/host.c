#include "host.h"
#include "launch.h"
#include "log.h"

#include <dlfcn.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <uuid/uuid.h>

const struct s32_host *s32_host;

static int setting(const char *name)
{
    const char *text = getenv(name);
    return text && text[0] && strcmp(text, "0") != 0;
}

int s32_headless(void)
{
    static int cached = -1;
    if (cached < 0) cached = setting("S32_HEADLESS");
    return cached;
}

int s32_muted(void)
{
    static int cached = -1;
    if (cached < 0) cached = setting("S32_MUTE");
    return cached;
}

static pthread_mutex_t ending_lock = PTHREAD_MUTEX_INITIALIZER;
static void (*ending[16])(void);
static unsigned ending_count;
static int leave_early;

static void run_ending(void)
{
    for (;;) {
        pthread_mutex_lock(&ending_lock);
        void (*work)(void) = ending_count ? ending[--ending_count] : NULL;
        pthread_mutex_unlock(&ending_lock);
        if (!work) return;
        work();
    }
}

void s32_at_exit(void (*work)(void))
{
    static int registered;
    pthread_mutex_lock(&ending_lock);
    int room = ending_count < sizeof(ending) / sizeof(ending[0]);
    if (room) ending[ending_count++] = work;
    if (!registered) {
        registered = 1;
        atexit(run_ending);
    }
    pthread_mutex_unlock(&ending_lock);
    if (!room) atexit(work);
}

void s32_leave_early(void) { leave_early = 1; }
int s32_leaves_early(void) { return leave_early; }

void s32_exit(int status)
{
    fflush(NULL);
    if (!leave_early) exit(status);
    run_ending();
    _exit(status);
}

#ifdef S32_SPLIT
#define LIBRARY "libs32host.dylib"

static char directory[PATH_MAX];

/* before the program can change the working directory */
void s32_host_prepare(void)
{
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    if (_NSGetExecutablePath(path, &size) != 0 || !realpath(path, directory)) return;
    char *slash = strrchr(directory, '/');
    if (slash) *slash = '\0';
}

static int found(char *path, const char *folder, const char *below)
{
    if (!folder || !folder[0]) return 0;
    snprintf(path, PATH_MAX, "%s%s/" LIBRARY, folder, below);
    return access(path, R_OK) == 0;
}

/* the library carries the LC_UUID of the runtime it was linked against */
static int same_build(const struct s32_host *host)
{
    Dl_info info;
    unsigned long size = 0;
    const char *wanted = host && dladdr(host, &info) ? (const char *)getsectiondata(info.dli_fbase, "__TEXT", "__core_uuid", &size) : NULL;
    const struct load_command *lc = (const void *)(&_mh_execute_header + 1);
    for (uint32_t k = 0; wanted && k < _mh_execute_header.ncmds; ++k, lc = (const void *)((const char *)lc + lc->cmdsize)) {
        if (lc->cmd != LC_UUID) continue;
        uuid_string_t own;
        uuid_unparse_upper(((const struct uuid_command *)lc)->uuid, own);
        return size == strlen(own) && !memcmp(own, wanted, size);
    }
    return 0;
}

/* a program may have used up its descriptors */
static void *open_library(const char *path)
{
    struct rlimit files, more;
    void *library = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
    if (library || getrlimit(RLIMIT_NOFILE, &files) != 0) return library;
    more = files;
    more.rlim_cur = files.rlim_cur < OPEN_MAX ? OPEN_MAX : files.rlim_cur + 64;
    if (more.rlim_cur > files.rlim_max) more.rlim_cur = files.rlim_max;
    if (more.rlim_cur <= files.rlim_cur || setrlimit(RLIMIT_NOFILE, &more) != 0) return NULL;
    library = dlopen(path, RTLD_LAZY | RTLD_GLOBAL);
    setrlimit(RLIMIT_NOFILE, &files);
    return library;
}

static const struct s32_host *open_host(int needed)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    const struct s32_host *host = __atomic_load_n(&s32_host, __ATOMIC_ACQUIRE);
    if (host) return host;
    pthread_mutex_lock(&lock);
    if (!s32_host) {
        static const char *const places[] = {"", "/../runtime/i386", "/../SharedSupport/32Silicon/Runtime", "/i386", "/32Silicon/Runtime", "/Runtime"};
        char path[PATH_MAX];
        int ok = 0;
        for (size_t k = 0; k < sizeof(places) / sizeof(places[0]) && !ok; ++k) ok = found(path, directory, places[k]);
        if (!ok && !found(path, getenv("S32_GUEST_LIBRARIES"), "")) {
            launch_log_by_name();
            s32_fatal("%s is missing beside the runtime in %s; install 32Silicon again", LIBRARY, directory);
        }
        void *library = open_library(path);
        const char *why = library ? NULL : dlerror();
        if (!library && needed) {
            launch_log_by_name();
            s32_fatal("could not open %s: %s", path, why);
        }
        if (!library) {
            pthread_mutex_unlock(&lock);
            return NULL;
        }
        host = dlsym(library, "s32_host_table");
        if (!same_build(host)) {
            launch_log_by_name();
            s32_fatal("%s is from another build than the runtime in %s; install 32Silicon again", path, directory);
        }
        __atomic_store_n(&s32_host, host, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&lock);
    return s32_host;
}

const struct s32_host *s32_host_open(void) { return open_host(1); }
const struct s32_host *s32_host_try(void) { return open_host(0); }
#else
extern const struct s32_host s32_host_table;

void s32_host_prepare(void) {}

const struct s32_host *s32_host_open(void)
{
    __atomic_store_n(&s32_host, &s32_host_table, __ATOMIC_RELEASE);
    return s32_host;
}

const struct s32_host *s32_host_try(void) { return s32_host_open(); }
#endif

/* Objective-C ends a child of a program with threads when the child is the first to use a class such as NSString */
void s32_host_before_fork(void)
{
    if (pthread_is_threaded_np()) bridge_need_host();
}

/* a program with a low hard limit can use up all the descriptors it may ever have */
void s32_host_descriptors(uint64_t most)
{
    if (most <= 256) bridge_need_host();
}

/* CoreFoundation once had to be loaded by the main thread. macOS 27 lets any thread do it; older systems are not tested,
   so there the library is opened before a program's first thread starts. */
void s32_host_before_threads(void)
{
    static int done;
    char version[32] = "";
    size_t size = sizeof(version);
    if (__atomic_exchange_n(&done, 1, __ATOMIC_RELAXED)) return;
    if (sysctlbyname("kern.osproductversion", version, &size, NULL, 0) != 0 || atoi(version) < 27) s32_host_open();
}
