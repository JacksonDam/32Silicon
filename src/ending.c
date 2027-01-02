#include "ending.h"
#include "cpu/backend.h"
#include "cpu/cpu.h"
#include "gmem.h"
#include "log.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <pthread.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

enum { FILES = 16, MISSING = 3, LOGS = 2, FAULTS = 4, TEXTS = 5, TEXT = 400, STACK_ABOVE = 16384, STACK_BELOW = 32768, CALLS = 16, RECENT = 30, RAISED = 3, RAISED_CALLS = 8, PARAMETERS = 4 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char files[FILES][PATH_MAX], missing[MISSING][PATH_MAX], logs[LOGS][PATH_MAX], thrown[TEXT];
    unsigned nfiles, nmissing, nlogs;
    uint64_t thrown_at;
    struct {
        int sig;
        uint32_t eip, address;
        uint64_t at;
    } faults[FAULTS];
    unsigned nfaults;
    struct {
        uint32_t code, flags, count, parameters[PARAMETERS], calls[RAISED_CALLS];
        char type[TEXT], text[TEXT];
        uint64_t at;
    } raised[RAISED];
    unsigned nraised;
} seen;

static double ago(uint64_t at)
{
    return (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - at) / 1e9;
}

static int is_text_log(const char *path)
{
    const char *kind = strrchr(path, '.');
    return kind && (!strcasecmp(kind, ".log") || !strcasecmp(kind, ".txt"));
}

static void keep(char ring[][PATH_MAX], unsigned *count, unsigned room, const char *path)
{
    for (unsigned k = 0; k < room && k < *count; ++k)
        if (!strcmp(ring[(*count - 1 - k) % room], path)) return;
    strlcpy(ring[(*count)++ % room], path, PATH_MAX);
}

void s32_end_opened(const char *path, int writes)
{
    int saved = errno;
    if (!path || !*path || !strncmp(path, "/dev/", 5) || pthread_mutex_trylock(&lock) != 0) return;
    if (writes && is_text_log(path)) keep(seen.logs, &seen.nlogs, LOGS, path);
    else keep(seen.files, &seen.nfiles, FILES, path);
    pthread_mutex_unlock(&lock);
    errno = saved;
}

void s32_end_missing(const char *path)
{
    if (pthread_mutex_trylock(&lock) != 0) return;
    keep(seen.missing, &seen.nmissing, MISSING, path);
    pthread_mutex_unlock(&lock);
}

void s32_end_fault(int sig, uint32_t eip, uint32_t address)
{
    unsigned k = __atomic_fetch_add(&seen.nfaults, 1, __ATOMIC_RELAXED) % FAULTS;
    seen.faults[k].sig = sig;
    seen.faults[k].eip = eip;
    seen.faults[k].address = address;
    seen.faults[k].at = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

void s32_end_thrown(const char *format, ...)
{
    int saved = errno;
    if (pthread_mutex_trylock(&lock) != 0) return;
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(seen.thrown, sizeof(seen.thrown), format, arguments);
    va_end(arguments);
    seen.thrown_at = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_unlock(&lock);
    errno = saved;
}

static void replace(char *text, size_t size, const char *what, const char *with)
{
    size_t length = what ? strlen(what) : 0;
    if (length < 2) return;
    for (char *at = text; (at = strcasestr(at, what));) {
        char rest[2 * TEXT];
        if ((at > text && isalnum((unsigned char)at[-1])) || isalnum((unsigned char)at[length])) {
            ++at;
            continue;
        }
        strlcpy(rest, at + length, sizeof(rest));
        snprintf(at, size - (size_t)(at - text), "%s%s", with, rest);
        at += strlen(with);
    }
}

/* People put their logs on the web: no home folder, name, address, or number of an account. */
static void without_names(char *text, size_t size, int ask)
{
    replace(text, size, getenv("HOME"), "~");
    for (char *at = text; (at = strstr(at, "/Users/"));) {
        char *end = at + 7 + strcspn(at + 7, "/\\");
        if (!strncmp(at + 7, "Shared", 6)) at = end;
        else memmove(at + 1, end, strlen(end) + 1), *at++ = '~';
    }
    struct passwd *user = ask ? getpwuid(getuid()) : NULL;
    if (user) {
        replace(text, size, user->pw_gecos, "(name)");
        replace(text, size, user->pw_name, "(name)");
    }
    replace(text, size, getenv("USER"), "(name)");
    for (char *at = text; *at;) {
        size_t digits = strspn(at, "0123456789"), word = strcspn(at, " \t\"'<>()|,;");
        char *sign = memchr(at, '@', word);
        if (digits >= 11) memset(at, '.', digits), at += digits;
        else if (sign && sign > at && memchr(sign, '.', word - (size_t)(sign - at))) memset(at, '.', word), at += word;
        else at += digits ? digits : 1;
    }
}

static void say(const char *before, const char *text, int ask)
{
    char out[2 * TEXT];
    snprintf(out, sizeof(out), "%s", text);
    for (char *p = out; *p; ++p)
        if ((unsigned char)*p < 32) *p = ' ';
    without_names(out, sizeof(out), ask);
    fprintf(s32_log_stream(), "%s%s\n", before, out);
}

static void report_memory(void)
{
    struct gmem_space space;
    gmem_look(&space);
    const double mb = 1048576;
    fprintf(s32_log_stream(), "  its 4096 MB of addresses: %.0f MB in use, %.0f MB only reserved, %.0f MB free, the largest free piece %.0f MB\n",
            space.used / mb, space.reserved / mb, space.free / mb, space.largest / mb);
    if (space.refused)
        fprintf(s32_log_stream(), "  %u times no room was left for more memory, the last time for %.1f MB, %.1f s ago\n", space.refused,
                space.refused_size / mb, ago(space.refused_at));
    task_vm_info_data_t vm;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    uint64_t whole = 0;
    size_t size = sizeof(whole);
    sysctlbyname("hw.memsize", &whole, &size, NULL, 0);
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &count) == KERN_SUCCESS && count >= TASK_VM_INFO_REV1_COUNT)
        fprintf(s32_log_stream(), "  with what macOS keeps for it, %.0f MB of this Mac's %.0f GB\n", vm.phys_footprint / mb, whole / mb / 1024);
}

static void report_faults(void)
{
    unsigned count = __atomic_load_n(&seen.nfaults, __ATOMIC_RELAXED);
    for (unsigned k = count > FAULTS ? count - FAULTS : 0; k < count; ++k) {
        char where[512];
        cpu_describe(where, sizeof(where), seen.faults[k % FAULTS].eip);
        fprintf(s32_log_stream(), "  it handled signal %d itself, its fault %u, %.1f s ago: %08x %s, address %08x\n", seen.faults[k % FAULTS].sig, k + 1,
                ago(seen.faults[k % FAULTS].at), seen.faults[k % FAULTS].eip, where, seen.faults[k % FAULTS].address);
    }
}

/* The folder that holds the program's bundle, or a bare program. Names of files elsewhere are the user's affair. */
static size_t place(char *out)
{
    uint32_t size = PATH_MAX;
    char path[PATH_MAX];
    if (_NSGetExecutablePath(path, &size) != 0) return 0;
    char *end = strstr(path, ".app/");
    if (end) *end = 0;
    end = strrchr(path, '/');
    if (!end) return 0;
    *end = 0;
    return realpath(path, out) ? strlcat(out, "/", PATH_MAX) : 0;
}

static int can_be_named(const char *path, const char *folder, size_t length, char name[PATH_MAX])
{
    char real[PATH_MAX];
    const char *home = getenv("HOME");
    size_t home_length = home ? strlen(home) : 0;
    if (!realpath(path, real)) strlcpy(real, path, sizeof(real));
    int beside = length && !strncasecmp(real, folder, length);
    strlcpy(name, beside ? real + length : real, PATH_MAX);
    return beside || *path != '/' || (home_length && !strncmp(path, home, home_length) && !strncmp(path + home_length, "/Library/", 9));
}

static void report_log_end(const char *path, const char *name, int ask)
{
    char text[2048], title[PATH_MAX + 64];
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    off_t size = fd < 0 ? 0 : lseek(fd, 0, SEEK_END);
    ssize_t got = size > 0 ? pread(fd, text, sizeof(text) - 1, size > (off_t)sizeof(text) - 1 ? size - (off_t)sizeof(text) + 1 : 0) : 0;
    if (fd >= 0) close(fd);
    while (got > 0 && strchr("\r\n", text[got - 1])) --got;
    if (got <= 0) return;
    text[got] = 0;
    char *from = text + got;
    for (int lines = 0; from > text; --from)
        if (from[-1] == '\n' && ++lines == 3) break;
    snprintf(title, sizeof(title), "the end of %s:", name);
    say("  ", title, ask);
    for (char *line = strtok(from, "\r\n"); line; line = strtok(NULL, "\r\n"))
        say("    ", line, ask);
}

static void report_files(int ask)
{
    static char folder[PATH_MAX], name[PATH_MAX];
    size_t length = place(folder);
    for (unsigned k = seen.nfiles > FILES ? seen.nfiles - FILES : 0; k < seen.nfiles; ++k)
        if (can_be_named(seen.files[k % FILES], folder, length, name)) say(k + 1 == seen.nfiles ? "  the last file it opened: " : "  it opened ", name, ask);
    for (unsigned k = seen.nmissing > MISSING ? seen.nmissing - MISSING : 0; k < seen.nmissing; ++k)
        if (can_be_named(seen.missing[k % MISSING], folder, length, name)) say("  it did not find ", name, ask);
    for (unsigned k = seen.nlogs > LOGS ? seen.nlogs - LOGS : 0; k < seen.nlogs; ++k)
        if (can_be_named(seen.logs[k % LOGS], folder, length, name)) report_log_end(seen.logs[k % LOGS], name, ask);
}

static int speaks_of_an_error(const char *text)
{
    static const char *const words[] = {"error", "fail", "could not", "couldn't", "cannot", "can't", "unable", "invalid", "corrupt", "assert", "exception",
                                        "fatal", "memory", "missing", "not found", "unexpected", "mismatch", "ran out", "abort", "illegal"};
    for (size_t k = 0; strchr(text, ' ') && k < sizeof(words) / sizeof(words[0]); ++k)
        if (strcasestr(text, words[k])) return 1;
    return 0;
}

/* A text of 8-bit characters or of UTF-16, cut where it gets too long. 0 when there is something else. */
static int text_at(uint32_t address, char out[TEXT], unsigned least)
{
    unsigned n = 0, wide = gmem_page_prot(address) > 0 && gmem_page_prot(address + 3) > 0 && gr8(address) && !gr8(address + 1) ? 2 : 1;
    for (uint32_t at = address; n < TEXT - 1; at += wide, ++n) {
        if (gmem_page_prot(at) <= 0 || gmem_page_prot(at + wide - 1) <= 0) return 0;
        unsigned c = wide == 2 ? gr16(at) : gr8(at);
        if (!c) break;
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c < 32 || (c > 126 && c < 0xa0)) return 0;
        out[n] = c > 126 ? '?' : (char)c;
    }
    out[n] = 0;
    return n >= least;
}

static unsigned collect(uint32_t from, uint32_t to, char found[TEXTS][TEXT], unsigned count, int patterns)
{
    char text[TEXT];
    for (uint32_t at = from & ~3u; at < to && count < TEXTS; at += 4) {
        if (gmem_page_prot(at) <= 0) {
            at |= GMEM_PAGE - 4;
            continue;
        }
        uint32_t value = gr32(at);
        if (value < GMEM_PAGE || value >= STUB_BASE || !text_at(value, text, 12) || !speaks_of_an_error(text)) continue;
        int known = patterns != (strchr(text, '%') != NULL);
        for (unsigned k = 0; k < count; ++k) known |= strstr(found[k], text) != NULL;
        if (!known) memcpy(found[count++], text, sizeof(text));
    }
    return count;
}

/* Few programs write down why they give up, but the text was made on the stack or passed to a function there. */
static void report_texts(uint32_t esp, uint32_t high, int ask)
{
    static char found[TEXTS][TEXT];
    uint32_t top = high > esp && high - esp < STACK_ABOVE ? high : esp + STACK_ABOVE, low = esp > STACK_BELOW ? esp - STACK_BELOW : 0;
    unsigned count = 0;
    for (int patterns = 0; patterns < 2 && !count; ++patterns) {
        count = collect(esp, top, found, count, patterns);
        count = collect(low, esp, found, count, patterns);
    }
    for (unsigned k = 0; k < count; ++k) say("  a text on its stack: ", found[k], ask);
}

/* where code without frame pointers was called from */
static void report_calls(uint32_t esp, uint32_t high)
{
    uint32_t last = 0;
    unsigned count = 0;
    for (uint32_t at = esp & ~3u; (at < high || high < esp) && at - (esp & ~3u) < STACK_ABOVE && count < CALLS && gmem_page_prot(at) > 0; at += 4) {
        char where[512];
        uint32_t value = gr32(at);
        if (value == last || !cpu_follows_call(value)) continue;
        cpu_describe(where, sizeof(where), last = value);
        fprintf(s32_log_stream(), "%s %08x %s\n", count++ ? "   " : "  return addresses on its stack:\n   ", value, where);
    }
}

static uint32_t peek(uint32_t address)
{
    return gmem_page_prot(address) > 0 && gmem_page_prot(address + 3) > 0 ? gr32(address) : 0;
}

void s32_end_raised(uint32_t code, uint32_t flags, uint32_t count, uint32_t parameters, uint32_t esp)
{
    enum { CPP = 0xe06d7363, CPP_MAGIC = 0x19930520, THREAD_NAME = 0x406d1388, DEBUG_TEXT = 0x40010006, NEAR = 4096 };
    if (code == THREAD_NAME || code == DEBUG_TEXT || pthread_mutex_trylock(&lock) != 0) return;
    unsigned k = seen.nraised++ % RAISED, calls = 0;
    memset(&seen.raised[k], 0, sizeof(seen.raised[k]));
    seen.raised[k].code = code;
    seen.raised[k].flags = flags;
    seen.raised[k].count = count;
    seen.raised[k].at = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    for (unsigned n = 0; n < count && n < PARAMETERS; ++n) seen.raised[k].parameters[n] = peek(parameters + 4 * n);
    for (uint32_t at = esp & ~3u; at < esp + NEAR && calls < RAISED_CALLS && gmem_page_prot(at) > 0; at += 4)
        if (cpu_follows_call(gr32(at))) seen.raised[k].calls[calls++] = gr32(at);
    if (code == CPP && count >= 3 && seen.raised[k].parameters[0] == CPP_MAGIC) {
        /* what Microsoft's compiler says about the thrown object: the first type that can catch it */
        uint32_t object = seen.raised[k].parameters[1], types = peek(seen.raised[k].parameters[2] + 12), type = peek(peek(types + 4) + 4);
        if (!type || !text_at(type + 8, seen.raised[k].type, 2)) seen.raised[k].type[0] = 0;
        int pointer = seen.raised[k].type[1] == 'P';
        if (!text_at(peek(pointer ? object : object + 4), seen.raised[k].text, 2)) seen.raised[k].text[0] = 0; /* or the one of std::exception */
    }
    pthread_mutex_unlock(&lock);
}

static void report_raised(int ask)
{
    for (unsigned k = seen.nraised > RAISED ? seen.nraised - RAISED : 0; k < seen.nraised; ++k) {
        unsigned r = k % RAISED;
        fprintf(s32_log_stream(), "  it raised the Windows exception %08x, its number %u, %.1f s ago, flags %x", seen.raised[r].code, k + 1, ago(seen.raised[r].at),
                seen.raised[r].flags);
        for (unsigned n = 0; n < seen.raised[r].count && n < PARAMETERS; ++n) fprintf(s32_log_stream(), "%s%08x", n ? " " : ", parameters ", seen.raised[r].parameters[n]);
        fputc('\n', s32_log_stream());
        if (seen.raised[r].type[0]) say("    a C++ exception of the type ", seen.raised[r].type, ask);
        if (seen.raised[r].text[0]) say("    with the text ", seen.raised[r].text, ask);
        for (unsigned n = 0; n < RAISED_CALLS && seen.raised[r].calls[n]; ++n) {
            char where[512];
            cpu_describe(where, sizeof(where), seen.raised[r].calls[n]);
            fprintf(s32_log_stream(), "    %s %08x %s\n", n ? "        " : "raised by", seen.raised[r].calls[n], where);
        }
    }
}

void s32_end_report(uint32_t esp, uint32_t high, int crashed)
{
    static int told;
    if (__atomic_exchange_n(&told, 1, __ATOMIC_SEQ_CST)) return;
    if (esp && !crashed) report_calls(esp, high);
    report_memory();
    report_faults();
    if (pthread_mutex_trylock(&lock) != 0) return;
    report_raised(!crashed);
    if (seen.thrown[0] && ago(seen.thrown_at) < RECENT) {
        char before[64];
        snprintf(before, sizeof(before), "  %.1f s ago it threw ", ago(seen.thrown_at));
        say(before, seen.thrown, !crashed);
    }
    if (esp && !crashed) report_texts(esp, high, 1);
    report_files(!crashed);
    pthread_mutex_unlock(&lock);
}
