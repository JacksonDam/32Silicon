#include "record.h"
#include "cpu/cpu.h"
#include "host.h"
#include "log.h"

#include <errno.h>
#include <execinfo.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

enum { MAX_MISSING = 256, MAX_ALERTS = 8, TEXT = 512, MAX_SAMPLES = 1800, MAX_NOTES = 12, SETTLED = 300 };

struct memory {
    double resident;
    double footprint;
    double virtual_size;
};

static struct {
    int active;
    int written;
    char path[1024];
    char program[1024];
    char bundle[1024];
    char identifier[256];
    char version[64];
    double started;
    double first_frame;
    double first_frame_cpu;
    double first_window;
    struct memory first_frame_memory;
    struct memory memory_30s;
    unsigned long frames;
    unsigned windows;
    struct {
        char name[128];
        char library[160];
        unsigned count;
    } missing[MAX_MISSING];
    unsigned nmissing;
    char alerts[MAX_ALERTS][TEXT];
    unsigned nalerts;
    char notes[MAX_NOTES][TEXT];
    unsigned nnotes, told;
    char helper[128];
    double opengl; /* when the first context came */
    unsigned looked, stalls;
    char crash[TEXT];
    char fatal[TEXT];
    char exit_how[32];
    int exit_status;
    pid_t pid;
    struct {
        float t, cpu, pcpu;
        unsigned long frames;
        double instructions;
        int front;
    } samples[MAX_SAMPLES];
    unsigned nsamples;
} r;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static double cpu_seconds(void)
{
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_utime.tv_sec + usage.ru_utime.tv_usec / 1e6 + usage.ru_stime.tv_sec + usage.ru_stime.tv_usec / 1e6;
}

static void memory_now(struct memory *m, double *peak_resident, double *peak_footprint)
{
    const double mb = 1024.0 * 1024.0;
    struct mach_task_basic_info basic;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&basic, &count) == KERN_SUCCESS) {
        m->resident = basic.resident_size / mb;
        m->virtual_size = basic.virtual_size / mb;
        if (peak_resident) *peak_resident = basic.resident_size_max / mb;
    }
    task_vm_info_data_t vm;
    count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &count) == KERN_SUCCESS) {
        m->footprint = count >= TASK_VM_INFO_REV1_COUNT ? vm.phys_footprint / mb : -1;
        if (peak_footprint) *peak_footprint = count >= TASK_VM_INFO_REV3_COUNT ? vm.ledger_phys_footprint_peak / mb : -1;
    }
}

static void put_memory(FILE *f, const char *name, const struct memory *m)
{
    fprintf(f, ", \"%s\": {\"rss_mb\": %.1f, \"footprint_mb\": %.1f, \"virtual_mb\": %.0f}", name, m->resident, m->footprint,
            m->virtual_size);
}

static void copy(char *out, size_t size, const char *text)
{
    snprintf(out, size, "%s", text ? text : "");
}

static int wake[2] = {-1, -1};
static volatile sig_atomic_t pending_signal, pending_fault;
static char fault_function[128];
static void *abort_frames[48];
static int abort_count;
static pthread_t refresher;

static uint32_t owned;

static void finish(int number)
{
    s32_record_exit("signal", number);
    s32_record_write();
    signal(number, SIG_DFL);
    sigset_t one;
    sigemptyset(&one);
    sigaddset(&one, number);
    pthread_sigmask(SIG_UNBLOCK, &one, NULL);
    raise(number);
}

static void on_signal(int number)
{
    if (r.pid != getpid()) {
        signal(number, SIG_DFL);
        raise(number);
        return;
    }
    if (wake[1] < 0 || number == SIGPIPE) {
        finish(number);
        return;
    }
    if (!pending_signal) pending_signal = number;
    char byte = 1;
    if (write(wake[1], &byte, 1) != 1) finish(number);
    /* nothing of the program runs any more; half a second is for a thread that holds a lock here */
    for (int k = 0; k < 50; ++k) nanosleep(&(struct timespec){0, 10000000}, NULL);
    signal(number, SIG_DFL);
    raise(number);
}

static int tell_refresher(int number, const char *function)
{
    if (wake[1] < 0 || pthread_equal(pthread_self(), refresher)) return 0;
    strlcpy(fault_function, function, sizeof(fault_function));
    pending_fault = number;
    char byte = 1;
    if (write(wake[1], &byte, 1) != 1) return 0;
    for (int k = 0; k < 50 && pending_fault; ++k) nanosleep(&(struct timespec){0, 10000000}, NULL);
    return 1;
}

void s32_record_fault(int number, const char *function)
{
    if (r.active && r.pid == getpid()) tell_refresher(number, function);
}

static void name_abort_frames(void)
{
    backtrace_symbols_fd(abort_frames, abort_count, s32_log_fd());
}

/* abort() of the system's code or of ours: it may hold any lock, so another thread does what needs one */
static void on_abort(int number)
{
    static const char text[] = "32silicon: ended by signal 6, from abort() outside the program or sent to it:\n";
    if (r.pid == getpid()) {
        s32_log_write(text);
        abort_count = backtrace(abort_frames, 48);
        if (!tell_refresher(number, "abort()")) name_abort_frames();
    }
    signal(number, SIG_DFL);
    raise(number);
}

static void at_exit(void)
{
    s32_record_exit("exit of the system", 0);
    s32_record_write();
}

static int is_owned(int number)
{
    return r.active && r.pid == getpid() && number > 0 && number < 32 && (owned & 1u << number) != 0;
}

void (*s32_record_default_action(int number))(int)
{
    return is_owned(number) ? on_signal : SIG_DFL;
}

void s32_record_handled(int number)
{
    if (!is_owned(number) || (number != SIGTERM && number != SIGINT && number != SIGHUP)) return;
    s32_record_exit("signal", number);
    s32_record_write();
}

int s32_record_running(void)
{
    return r.active && r.pid == getpid() && !r.exit_how[0];
}

int s32_record_early(void)
{
    return s32_record_running() && (!r.windows || (!r.frames && now() - r.started < 60));
}

static void own_signals(void)
{
    static const int always[] = {SIGTERM, SIGINT, SIGHUP};
    static const int others[] = {SIGPIPE, SIGQUIT, SIGALRM, SIGVTALRM, SIGPROF, SIGUSR1, SIGUSR2, SIGXCPU, SIGXFSZ};
    for (unsigned k = 0; k < sizeof(always) / sizeof(always[0]); ++k) signal(always[k], on_signal), owned |= 1u << always[k];
    for (unsigned k = 0; k < sizeof(others) / sizeof(others[0]); ++k) {
        struct sigaction now;
        if (sigaction(others[k], NULL, &now) || now.sa_handler != SIG_DFL) continue;
        signal(others[k], on_signal);
        owned |= 1u << others[k];
    }
    signal(SIGABRT, on_abort);
}

static int in_front;

void s32_record_front(int front) { __atomic_store_n(&in_front, front, __ATOMIC_RELAXED); }

static void sample(double t)
{
    unsigned n = r.nsamples;
    if (n >= MAX_SAMPLES) return;
    r.samples[n].t = (float)(t - r.started);
    r.samples[n].cpu = (float)cpu_seconds();
    struct rusage_info_v6 info;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V6, (rusage_info_t *)&info) == 0) {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        r.samples[n].instructions = (double)info.ri_instructions;
        r.samples[n].pcpu = (float)((double)(info.ri_user_ptime + info.ri_system_ptime) * tb.numer / tb.denom / 1e9);
    }
    r.samples[n].frames = __atomic_load_n(&r.frames, __ATOMIC_RELAXED);
    r.samples[n].front = __atomic_load_n(&in_front, __ATOMIC_RELAXED);
    __atomic_store_n(&r.nsamples, n + 1, __ATOMIC_RELEASE);
}

static void log_line(const char *text)
{
    if (s32_log_in_file() && r.pid == getpid()) s32_log_write(text);
}

static void log_notes(void)
{
    if (pthread_mutex_trylock(&lock) != 0) return;
    for (unsigned k = r.nnotes > r.told + MAX_NOTES ? r.nnotes - MAX_NOTES : r.told; k < r.nnotes; ++k) {
        char line[TEXT + 32];
        snprintf(line, sizeof(line), "32silicon:   earlier it %s\n", r.notes[k % MAX_NOTES]);
        log_line(line);
    }
    r.told = r.nnotes;
    pthread_mutex_unlock(&lock);
}

static void describe_shaders(char *out, size_t size)
{
    out[0] = 0;
#ifdef S32_MGL
    if (r.opengl && s32_host && s32_host->mgl_shaders) s32_host->mgl_shaders(out, size);
#endif
}

/* A program that shows nothing leaves no trace otherwise: neither a window nor a message. */
static void look_for_picture(double t)
{
    const char *what = !r.windows && !r.frames ? "no window yet" : r.opengl && !r.frames ? "nothing drawn with OpenGL yet" : NULL;
    r.looked = 1;
    if (!what || r.helper[0] || !s32_log_in_file() || r.pid != getpid()) return;
    char line[160];
    snprintf(line, sizeof(line), "32silicon: %s after %.0f s\n", what, t - r.started);
    log_line(line);
    cpu_report_main_thread();
    log_notes();
}

/* A program that stops after its first pictures: whether shaders are still compiled, and where its threads are. */
static void look_for_next_picture(double t)
{
    static const int after[] = {30, 60, 120, 300, 600};
    static unsigned long seen;
    static double since;
    static unsigned told;
    static int first;
    if (!r.opengl) return;
    if (!first) {
        const char *text = getenv("S32_STALL_SECONDS");
        first = text && atoi(text) > 0 ? atoi(text) : after[0];
    }
    unsigned long frames = __atomic_load_n(&r.frames, __ATOMIC_RELAXED);
    if (frames != seen || !since) {
        seen = frames;
        since = frames ? t : r.opengl;
        told = 0;
    }
    if (told == sizeof(after) / sizeof(after[0]) || t - since < (told ? after[told] : first) || r.stalls >= 10) return;
    ++told;
    if (frames > SETTLED || !s32_log_in_file() || r.pid != getpid()) return;
    ++r.stalls;
    char line[3072], shaders[2600];
    describe_shaders(shaders, sizeof(shaders));
    snprintf(line, sizeof(line), "32silicon: no new OpenGL picture for %d s, %lu until now%s%s\n", (int)(t - since), frames, shaders[0] ? "; " : "", shaders);
    log_line(line);
    if (told == 1 || told == 4) cpu_report_threads();
}

static void *refresh(void *unused)
{
    (void)unused;
    sigset_t others;
    sigemptyset(&others);
    for (int k = 1; k < 32; ++k)
        if (owned & 1u << k) sigaddset(&others, k);
    pthread_sigmask(SIG_BLOCK, &others, NULL);
    double next = now() + 5, tick = now() + 1;
    for (;;) {
        double left = (tick < next ? tick : next) - now();
        struct pollfd p = {wake[0], POLLIN, 0};
        if (left > 0 && poll(&p, 1, (int)(left * 1000) + 1) < 0 && errno != EINTR) sleep(1);
        if (pending_fault) {
            if (pending_fault == SIGABRT) name_abort_frames();
            snprintf(r.crash, sizeof(r.crash), "signal %d in %s outside the program", (int)pending_fault, fault_function);
            s32_record_exit("fault", pending_fault);
            s32_record_write();
            char byte;
            if (read(wake[0], &byte, 1) == 1) pending_fault = 0;
        }
        if (pending_signal) finish(pending_signal);
        double t = now();
        if (t >= tick) {
            tick += 1;
            sample(t);
        }
        if (!r.looked && t - r.started >= 20) look_for_picture(t);
        look_for_next_picture(t);
        if (t < next) continue;
        next += 5;
        if (r.memory_30s.resident < 0 && now() - r.started >= 30) memory_now(&r.memory_30s, NULL, NULL);
        s32_record_write();
    }
    return NULL;
}

static double number_in(const char *text, const char *key)
{
    const char *at = strstr(text, key);
    return at ? atof(at + strlen(key)) : -1;
}

/* A run that was killed, or stopped by one of macOS's libraries, cannot say so. Its record still says that it is running. */
static void log_previous(void)
{
    char text[8192];
    FILE *f = fopen(r.path, "r");
    if (!f) return;
    char *whole = NULL;
    size_t size = 0, got;
    while ((got = fread(text, 1, sizeof(text), f)) > 0) {
        char *more = realloc(whole, size + got + 1);
        if (!more) break;
        whole = more;
        memcpy(whole + size, text, got);
        whole[size += got] = 0;
    }
    fclose(f);
    if (whole && strstr(whole, "\"exit\": \"running\"") && strstr(whole, "\"crash\": \"\"")) {
        int pid = (int)number_in(whole, "\"pid\": ");
        if (pid > 0 && pid != getpid() && kill(pid, 0) != 0 && errno == ESRCH) {
            snprintf(text, sizeof(text), "32silicon: the run before this one stopped without a word, %.0f s after its start or up to 5 s later, "
                     "with %.0f windows and %.0f frames: it was killed from outside, or it crashed in macOS, which then has a crash report\n",
                     number_in(whole, "\"duration\": "), number_in(whole, "\"windows\": "), number_in(whole, "\"frames\": "));
            log_line(text);
        }
    }
    free(whole);
}

static void runtime_version(char *out, size_t size)
{
    char path[PATH_MAX];
    if (!r.bundle[0] || snprintf(path, sizeof(path), "%s/Contents/SharedSupport/32Silicon/Runtime/Version", r.bundle) >= (int)sizeof(path)) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (!fgets(out, (int)size, f)) out[0] = '\0';
    fclose(f);
    out[strcspn(out, "\r\n")] = '\0';
}

static void log_start(void)
{
    char line[1400], system[32] = "", model[64] = "", date[32] = "", ours[64] = "";
    size_t size = sizeof(system);
    time_t when = time(NULL);
    struct tm local;
    const char *name = strrchr(r.program, '/');
    name = name ? name + 1 : r.program;
    sysctlbyname("kern.osproductversion", system, &size, NULL, 0);
    size = sizeof(model);
    sysctlbyname("hw.model", model, &size, NULL, 0);
    if (localtime_r(&when, &local)) strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &local);
    if (r.helper[0]) {
        snprintf(line, sizeof(line), "32silicon: %s: helper %s started\n", date, r.helper);
    } else {
        runtime_version(ours, sizeof(ours));
        snprintf(line, sizeof(line), "32silicon: %s: started %s%s%s on macOS %s%s%s%s%s\n", date, r.identifier[0] ? r.identifier : name,
                 r.version[0] ? " " : "", r.version, system, model[0] ? ", " : "", model, ours[0] ? ", with 32Silicon " : "", ours);
    }
    log_line(line);
}

void s32_record_start(const char *program, const char *bundle)
{
    const char *path = getenv("S32_RECORD");
    if (!path || !*path) return;
    const char *owner = getenv("S32_RECORD_PID");
    copy(r.program, sizeof(r.program), program);
    r.pid = getpid();
    if (owner && atoi(owner) != (int)getpid()) { /* a program that this one started: the log names it, the record is not its */
        const char *name = strrchr(r.program, '/');
        copy(r.helper, sizeof(r.helper), name ? name + 1 : r.program);
        r.started = now();
        log_start();
        return;
    }
    char pid[16];
    snprintf(pid, sizeof(pid), "%d", (int)getpid());
    setenv("S32_RECORD_PID", pid, 1);
    copy(r.path, sizeof(r.path), path);
    copy(r.bundle, sizeof(r.bundle), bundle);
    if (bundle && *bundle) s32_host_open()->bundle_info(bundle, r.identifier, sizeof(r.identifier), r.version, sizeof(r.version));
    r.started = now();
    log_start();
    if (!owner) log_previous();
    r.first_frame = r.first_frame_cpu = r.first_window = -1;
    r.first_frame_memory.resident = r.memory_30s.resident = -1;
    r.active = 1;
    own_signals();
    if (pipe(wake) == 0) {
        fcntl(wake[1], F_SETFL, O_NONBLOCK);
        fcntl(wake[0], F_SETFD, FD_CLOEXEC);
        fcntl(wake[1], F_SETFD, FD_CLOEXEC);
        if (pthread_create(&refresher, NULL, refresh, NULL) == 0) pthread_detach(refresher);
        else close(wake[0]), close(wake[1]), wake[0] = wake[1] = -1;
    }
    s32_at_exit(at_exit);
    s32_record_write();
}

int s32_record_missing(const char *name)
{
    int first = 0;
    if (!r.active) return 0;
    pthread_mutex_lock(&lock);
    unsigned k = 0;
    while (k < r.nmissing && strcmp(r.missing[k].name, name)) ++k;
    if (k == r.nmissing && k < MAX_MISSING) copy(r.missing[r.nmissing++].name, sizeof(r.missing[0].name), name);
    if (k < r.nmissing) first = !r.missing[k].count++;
    pthread_mutex_unlock(&lock);
    return first;
}

void s32_record_missing_library(const char *name, const char *library)
{
    pthread_mutex_lock(&lock);
    for (unsigned k = 0; library && k < r.nmissing; ++k) {
        if (!strcmp(r.missing[k].name, name)) copy(r.missing[k].library, sizeof(r.missing[k].library), library);
    }
    pthread_mutex_unlock(&lock);
}

int s32_record_noting(void) { return r.started && r.frames <= SETTLED; }

/* What did not work before a program gave up. Kept until it has drawn for a while, printed when it ends early. */
void s32_record_note(const char *format, ...)
{
    if (!s32_record_noting()) return;
    int saved = errno;
    char text[TEXT];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    s32_debug("note: the program %s", text);
    pthread_mutex_lock(&lock);
    unsigned kept = r.nnotes < MAX_NOTES ? r.nnotes : MAX_NOTES, k = 0;
    while (k < kept && strcmp(r.notes[k], text)) ++k;
    if (k == kept) copy(r.notes[r.nnotes++ % MAX_NOTES], TEXT, text);
    pthread_mutex_unlock(&lock);
    errno = saved;
}

void s32_record_opengl(void)
{
    if (!r.opengl) r.opengl = now();
}

/* exec: what comes next in the log is the other program's */
void s32_record_exec(const char *path)
{
    struct stat st;
    if (!r.started || r.pid != getpid()) return;
    if (path && (access(path, X_OK) != 0 || stat(path, &st) != 0 || !S_ISREG(st.st_mode))) return;
    if (path) s32_note("the program turns into %s", path);
    copy(r.exit_how, sizeof(r.exit_how), path ? "exec" : "");
    s32_record_write();
}

void s32_record_frame(void)
{
    if (!r.active) return;
    if (!r.frames++) {
        r.first_frame = now() - r.started;
        char line[96];
        snprintf(line, sizeof(line), "32silicon: first OpenGL frame after %.1f s\n", r.first_frame);
        log_line(line);
        r.first_frame_cpu = cpu_seconds();
        memory_now(&r.first_frame_memory, NULL, NULL);
    }
}

void s32_record_window(const char *title, int width, int height)
{
    s32_debug("window shown: \"%s\", %d x %d", title ? title : "", width, height);
    if (!r.active || r.windows++) return;
    r.first_window = now() - r.started;
    char line[512];
    snprintf(line, sizeof(line), "32silicon: first window after %.1f s: \"%s\", %d x %d\n", r.first_window, title ? title : "", width, height);
    log_line(line);
}

void s32_record_alert(const char *message, const char *detail)
{
    if (!r.started || r.nalerts >= MAX_ALERTS) return;
    char text[TEXT];
    snprintf(text, sizeof(text), "%s%s%s", message ? message : "", detail && *detail ? " -- " : "", detail ? detail : "");
    pthread_mutex_lock(&lock);
    if (r.nalerts < MAX_ALERTS) copy(r.alerts[r.nalerts++], TEXT, text);
    pthread_mutex_unlock(&lock);
    s32_note("the program shows a message: %s", text);
    s32_note_disks();
}

void s32_record_crash(const char *what, const char *where)
{
    if (!r.active || r.crash[0]) return;
    snprintf(r.crash, sizeof(r.crash), "%s at %s", what ? what : "?", where ? where : "?");
    s32_record_write();
}

void s32_record_fatal(const char *message)
{
    if (!r.started || r.fatal[0]) return;
    copy(r.fatal, sizeof(r.fatal), message);
    s32_record_exit("fatal", 70);
    s32_record_write();
}

void s32_record_not_loaded(const char *why)
{
    if (!r.started) return;
    copy(r.fatal, sizeof(r.fatal), why);
    s32_record_exit("not loaded", 66);
    s32_record_write();
}

void s32_record_exit_from(const char *how, int status, const char *where)
{
    if (!r.started || r.exit_how[0]) return;
    copy(r.exit_how, sizeof(r.exit_how), how);
    r.exit_status = status;
    char line[3072], from[256] = "", shaders[2600] = "";
    double t = now() - r.started;
    int early = r.helper[0] ? status != 0 : (!r.windows && !r.frames) || t < 10 || status;
    if (early && where && *where) snprintf(from, sizeof(from), ", from %s", where);
    if (r.helper[0])
        snprintf(line, sizeof(line), "32silicon: helper %s ended (%s %d) after %.1f s%s\n", r.helper, how, status, t, from);
    else
        snprintf(line, sizeof(line), "32silicon: ended (%s %d) after %.1f s with %u windows and %lu frames%s\n", how, status, t, r.windows,
                 r.frames, from);
    log_line(line);
    if (!r.helper[0]) describe_shaders(shaders, sizeof(shaders));
    if (shaders[0]) {
        snprintf(line, sizeof(line), "32silicon:   %s\n", shaders);
        log_line(line);
    }
    shaders[0] = 0;
    if (!r.helper[0] && s32_host && s32_host->mouse) s32_host->mouse(shaders, sizeof(shaders));
    if (shaders[0]) {
        snprintf(line, sizeof(line), "32silicon:   %s\n", shaders);
        log_line(line);
    }
    if (early) log_notes();
}

void s32_record_exit(const char *how, int status) { s32_record_exit_from(how, status, NULL); }

static void put_string(FILE *f, const char *text)
{
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        int length = s32_utf8_length((const char *)p);
        if (*p == '"' || *p == '\\') fprintf(f, "\\%c", *p);
        else if (*p < 0x20) fprintf(f, "\\u%04x", *p);
        else if (!length) fprintf(f, "\\\\x%02x", *p);
        else fwrite(p, 1, (size_t)length, f), p += length - 1;
    }
    fputc('"', f);
}

void s32_record_write(void)
{
    if (!r.active || r.pid != getpid()) return;
    static pthread_mutex_t writing = PTHREAD_MUTEX_INITIALIZER;
    if (pthread_mutex_trylock(&writing) != 0) return;
    char temporary[1100];
    snprintf(temporary, sizeof(temporary), "%s.%d.tmp", r.path, (int)getpid());
    FILE *f = fopen(temporary, "w");
    if (!f) {
        pthread_mutex_unlock(&writing);
        return;
    }
    fprintf(f, "{\"program\": ");
    put_string(f, r.program);
    fprintf(f, ", \"bundle\": ");
    put_string(f, r.bundle);
    fprintf(f, ", \"identifier\": ");
    put_string(f, r.identifier);
    fprintf(f, ", \"version\": ");
    put_string(f, r.version);
    fprintf(f, ", \"pid\": %d", (int)r.pid);
    fprintf(f, ", \"duration\": %.2f, \"first_window\": %.2f, \"first_frame\": %.2f, \"first_frame_cpu\": %.3f, \"frames\": %lu, \"windows\": %u, \"cpu\": %.2f",
            now() - r.started, r.first_window, r.first_frame, r.first_frame_cpu, r.frames, r.windows, cpu_seconds());
    struct memory current = {0};
    double peak_resident = -1, peak_footprint = -1;
    memory_now(&current, &peak_resident, &peak_footprint);
    put_memory(f, "memory", &current);
    if (r.first_frame_memory.resident >= 0) put_memory(f, "first_frame_memory", &r.first_frame_memory);
    if (r.memory_30s.resident >= 0) put_memory(f, "memory_30s", &r.memory_30s);
    fprintf(f, ", \"peak_rss_mb\": %.1f, \"peak_footprint_mb\": %.1f", peak_resident, peak_footprint);
    fprintf(f, ", \"timeline\": [");
    unsigned samples = __atomic_load_n(&r.nsamples, __ATOMIC_ACQUIRE);
    for (unsigned k = 0; k < samples; ++k)
        fprintf(f, "%s[%.2f, %lu, %.3f, %.0f, %.3f, %d]", k ? ", " : "", r.samples[k].t, r.samples[k].frames, r.samples[k].cpu,
                r.samples[k].instructions / 1e6, r.samples[k].pcpu, r.samples[k].front);
    fprintf(f, "]");
    fprintf(f, ", \"missing\": {");
    for (unsigned k = 0; k < r.nmissing; ++k) {
        if (k) fprintf(f, ", ");
        put_string(f, r.missing[k].name);
        fprintf(f, ": %u", r.missing[k].count);
    }
    fprintf(f, "}, \"missing_from\": {");
    for (unsigned k = 0, any = 0; k < r.nmissing; ++k) {
        if (!r.missing[k].library[0]) continue;
        if (any++) fprintf(f, ", ");
        put_string(f, r.missing[k].name);
        fprintf(f, ": ");
        put_string(f, r.missing[k].library);
    }
    fprintf(f, "}, \"alerts\": [");
    for (unsigned k = 0; k < r.nalerts; ++k) {
        if (k) fprintf(f, ", ");
        put_string(f, r.alerts[k]);
    }
    fprintf(f, "], \"notes\": [");
    unsigned kept = r.nnotes < MAX_NOTES ? r.nnotes : MAX_NOTES;
    for (unsigned k = 0; k < kept; ++k) {
        if (k) fprintf(f, ", ");
        put_string(f, r.notes[(r.nnotes - kept + k) % MAX_NOTES]);
    }
    fprintf(f, "], \"crash\": ");
    put_string(f, r.crash);
    fprintf(f, ", \"fatal\": ");
    put_string(f, r.fatal);
    fprintf(f, ", \"exit\": ");
    put_string(f, r.exit_how[0] ? r.exit_how : "running");
    fprintf(f, ", \"status\": %d}\n", r.exit_status);
    fclose(f);
    rename(temporary, r.path);
    r.written = 1;
    pthread_mutex_unlock(&writing);
}
