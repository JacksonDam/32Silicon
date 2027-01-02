#include "bridge.h"
#include "format.h"
#include "gabi.h"
#include "handles.h"
#include "ls_open.h"
#include "../host.h"
#include "../launch.h"
#include "../loader/loader.h"
#include "../log.h"
#include "../record.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSByteOrder.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <mach/machine.h>
#include <pthread/spawn.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

extern char **environ;

static int fail(struct gcall *c, int result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
    return result;
}

static void put_timeval(uint32_t address, const struct timeval *t)
{
    struct g_timeval g = {(int32_t)t->tv_sec, (int32_t)t->tv_usec};
    memcpy(g2h(address), &g, sizeof(g));
}

static void get_timeval(uint32_t address, struct timeval *t)
{
    struct g_timeval g;
    memcpy(&g, g2h(address), sizeof(g));
    t->tv_sec = g.tv_sec;
    t->tv_usec = g.tv_usec;
}

BRIDGE(b_alarm) { R32(c, alarm(A(c, 0))); }
BRIDGE(b_ualarm) { R32(c, ualarm(A(c, 0), A(c, 1))); }

BRIDGE(b_setitimer)
{
    struct itimerval value, old;
    memset(&value, 0, sizeof(value));
    if (A(c, 1)) {
        get_timeval(A(c, 1), &value.it_interval);
        get_timeval(A(c, 1) + 8, &value.it_value);
    }
    int r = setitimer((int)A(c, 0), A(c, 1) ? &value : NULL, &old);
    if (!r && A(c, 2)) {
        put_timeval(A(c, 2), &old.it_interval);
        put_timeval(A(c, 2) + 8, &old.it_value);
    }
    fail(c, r);
}

BRIDGE(b_getitimer)
{
    struct itimerval value;
    int r = getitimer((int)A(c, 0), &value);
    if (!r && A(c, 1)) {
        put_timeval(A(c, 1), &value.it_interval);
        put_timeval(A(c, 1) + 8, &value.it_value);
    }
    fail(c, r);
}

BRIDGE(b_adjtime)
{
    if (A(c, 0)) {
        guest_set_errno(EPERM);
        R32(c, (uint32_t)-1);
        return;
    }
    struct timeval old;
    int r = adjtime(NULL, &old);
    if (!r && A(c, 1)) put_timeval(A(c, 1), &old);
    fail(c, r);
}

BRIDGE(b_settimeofday)
{
    guest_set_errno(EPERM);
    R32(c, (uint32_t)-1);
}

static void put_rusage(uint32_t address, const struct rusage *u)
{
    struct g_rusage g;
    g.ru_utime = (struct g_timeval){(int32_t)u->ru_utime.tv_sec, (int32_t)u->ru_utime.tv_usec};
    g.ru_stime = (struct g_timeval){(int32_t)u->ru_stime.tv_sec, (int32_t)u->ru_stime.tv_usec};
    const long *fields = &u->ru_maxrss;
    for (int k = 0; k < 14; ++k) g.fields[k] = (int32_t)fields[k];
    memcpy(g2h(address), &g, sizeof(g));
}

static void wait_common(struct gcall *c, pid_t pid, uint32_t status_out, int options, uint32_t usage_out)
{
    int status = 0;
    struct rusage usage;
    memset(&usage, 0, sizeof(usage));
    int point = bridge_cancel_point_begin();
    pid_t r = wait4(pid, &status, options, usage_out ? &usage : NULL);
    bridge_cancel_point_end(point);
    if (r > 0 && status_out) gw32(status_out, (uint32_t)status);
    if (r > 0 && usage_out) put_rusage(usage_out, &usage);
    fail(c, r);
}

BRIDGE(b_wait3) { wait_common(c, -1, A(c, 0), (int)A(c, 1), A(c, 2)); }
BRIDGE(b_wait4) { wait_common(c, (pid_t)A(c, 0), A(c, 1), (int)A(c, 2), A(c, 3)); }

BRIDGE(b_waitid)
{
    siginfo_t info;
    memset(&info, 0, sizeof(info));
    int point = bridge_cancel_point_begin();
    int r = waitid((idtype_t)A(c, 0), (id_t)A(c, 1), &info, (int)A(c, 3));
    bridge_cancel_point_end(point);
    if (!r && A(c, 2)) {
        uint32_t g = A(c, 2);
        memset(g2h(g), 0, 64);
        gw32(g, (uint32_t)info.si_signo);
        gw32(g + 4, (uint32_t)info.si_errno);
        gw32(g + 8, (uint32_t)info.si_code);
        gw32(g + 12, (uint32_t)info.si_pid);
        gw32(g + 16, (uint32_t)info.si_uid);
        gw32(g + 20, (uint32_t)info.si_status);
    }
    fail(c, r);
}

BRIDGE(b_pselect)
{
    struct timespec t;
    if (A(c, 4)) {
        struct g_timespec g;
        memcpy(&g, AP(c, 4), sizeof(g));
        t.tv_sec = g.tv_sec;
        t.tv_nsec = g.tv_nsec;
    }
    sigset_t mask = A(c, 5) ? gr32(A(c, 5)) : 0;
    int point = bridge_cancel_point_begin();
    int r = pselect((int)A(c, 0), AP(c, 1), AP(c, 2), AP(c, 3), A(c, 4) ? &t : NULL, A(c, 5) ? &mask : NULL);
    bridge_cancel_point_end(point);
    fail(c, r);
}

BRIDGE(b_vfork)
{
    s32_host_before_fork();
    fail(c, fork());
}
BRIDGE(b_daemon)
{
    s32_host_before_fork();
    fail(c, daemon((int)A(c, 0), (int)A(c, 1)));
}

static char **host_vector(uint32_t vector)
{
    uint32_t n = 0;
    while (vector) {
        if (!gmem_is_mapped(vector + n * 4, 4)) {
            errno = EFAULT;
            return NULL;
        }
        if (!gr32(vector + n * 4)) break;
        if (++n > ARG_MAX / 4) {
            errno = E2BIG;
            return NULL;
        }
    }
    char **out = calloc(n + 1, sizeof(char *));
    if (!out) return NULL;
    for (uint32_t k = 0; k < n; ++k) out[k] = g2h(gr32(vector + 4 * k));
    return out;
}

struct spawn {
    pid_t pid;
    posix_spawn_file_actions_t *actions;
    posix_spawnattr_t *attr;
    cpu_type_t pref[4];
};

static int run_i386(const char *path, const struct spawn *spawn)
{
    char image[PATH_MAX];
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return 0;
    uint8_t head[4096];
    ssize_t n = pread(fd, head, sizeof(head), 0);
    close(fd);
    if (n < 8) return 0;
    uint32_t magic;
    memcpy(&magic, head, 4);
    int i386 = 0, arm64 = 0, x64 = 0;
    if (magic == MH_MAGIC) {
        struct mach_header mh;
        if ((size_t)n < sizeof(mh)) return 0;
        memcpy(&mh, head, sizeof(mh));
        i386 = mh.cputype == CPU_TYPE_I386 && mh.filetype == MH_EXECUTE;
    } else {
        if (magic != FAT_CIGAM && magic != FAT_CIGAM_64) return 0;
        uint32_t count = OSReadBigInt32(head, 4);
        size_t stride = magic == FAT_CIGAM ? sizeof(struct fat_arch) : sizeof(struct fat_arch_64);
        if (count > 64 || 8 + count * stride > (size_t)n) return 0;
        for (uint32_t k = 0; k < count; ++k) {
            cpu_type_t type = OSReadBigInt32(head, 8 + k * stride);
            i386 |= type == CPU_TYPE_I386;
            arm64 |= type == CPU_TYPE_ARM64;
            x64 |= type == CPU_TYPE_X86_64;
        }
    }
    if (!i386 && launch_wrapped_image(path, image)) {
        i386 = 1;
        arm64 = x64 = 0;
    }
    if (!i386) return 0;
    if (spawn && spawn->pref[0]) {
        for (int k = 0; k < 4; ++k) {
            cpu_type_t type = spawn->pref[k];
            if (type == CPU_TYPE_I386) return 1;
            if (type == CPU_TYPE_ANY) return !arm64 && !x64;
            if ((arm64 && type == CPU_TYPE_ARM64) || (x64 && type == CPU_TYPE_X86_64)) return 0;
        }
        return 0;
    }
    return !arm64 && !x64;
}

static char **child_environment(char **envp, char *cpu, char *program)
{
    static const char *const settings[] = {
        "S32_GUEST_LIBRARIES", "S32_OS_VERSION", "S32_SDK_VERSION", "S32_GPU_VENDOR", "S32_HOST_TIMEBASE",
        "S32_JIT", "S32_MGL", "S32_GAME_FIXES", "S32_HEADLESS", "S32_MUTE", "S32_NO_NETWORK",
        "S32_NO_IPC", "S32_STEAM_REMOTE_DIR", "S32_CAPTURE_TEST_DEVICES", "S32_NO_LOG_FILE",
        "S32_NO_WINDOW_SERVER", "S32_GUEST_FOLDER", "S32_SHOWN_FOLDER",
    };
    size_t n = 0;
    while (envp[n]) ++n;
    char **out = calloc(n + sizeof(settings) / sizeof(*settings) + 3, sizeof(*out));
    if (!out) return NULL;
    size_t given = n;
    n = 0;
    for (size_t k = 0; k < given; ++k) {
        if (strncmp(envp[k], S32_CHILD_DYLD "DYLD_", sizeof(S32_CHILD_DYLD "DYLD_") - 1)) out[n++] = envp[k];
    }
    for (size_t k = 0; k < sizeof(settings) / sizeof(*settings); ++k) {
        const char *key = settings[k];
        size_t len = strlen(key);
        size_t i = 0;
        while (i < n && (strncmp(out[i], key, len) || out[i][len] != '=')) ++i;
        if (i != n) continue;
        for (char **item = environ; *item; ++item) {
            if (!strncmp(*item, key, len) && (*item)[len] == '=') {
                out[n++] = *item;
                break;
            }
        }
    }
    out[n++] = cpu;
    out[n++] = program;
    for (size_t k = 0; k < n; ++k) {
        if (strncmp(out[k], "DYLD_", 5)) continue;
        /* meant for the program: today's dyld would load i386 libraries into the runtime itself, and end it */
        size_t len = strlen(out[k]) + sizeof(S32_CHILD_DYLD);
        char *kept = malloc(len);
        if (!kept) continue;
        snprintf(kept, len, S32_CHILD_DYLD "%s", out[k]);
        out[k] = kept;
    }
    return out;
}

static void free_environment(char **env)
{
    for (char **item = env; item && *item; ++item) {
        if (!strncmp(*item, S32_CHILD_DYLD "DYLD_", sizeof(S32_CHILD_DYLD "DYLD_") - 1)) free(*item);
    }
    free(env);
}

static int host_launch(const char *path, char **argv, char **envp, struct spawn *spawn)
{
    if (spawn) return posix_spawn(&spawn->pid, path, spawn->actions, spawn->attr, argv, envp);
    execve(path, argv, envp);
    return errno;
}

/* A guest slice preference applies to the helper, never to the runtime that loads it. */
static int spawn_runtime(const char *path, char **argv, char **envp, struct spawn *spawn)
{
    if (!spawn || !spawn->pref[0]) return host_launch(path, argv, envp, spawn);
    posix_spawnattr_t attr;
    int err = posix_spawnattr_init(&attr);
    if (err) return err;
    short flags;
    pid_t group;
    sigset_t mask, def;
    if (!(err = posix_spawnattr_getflags(spawn->attr, &flags)) &&
        !(err = posix_spawnattr_getpgroup(spawn->attr, &group)) &&
        !(err = posix_spawnattr_getsigmask(spawn->attr, &mask)) &&
        !(err = posix_spawnattr_getsigdefault(spawn->attr, &def)) &&
        !(err = posix_spawnattr_setflags(&attr, flags)) &&
        !(err = posix_spawnattr_setpgroup(&attr, group)) &&
        !(err = posix_spawnattr_setsigmask(&attr, &mask)) &&
        !(err = posix_spawnattr_setsigdefault(&attr, &def)))
        err = posix_spawn(&spawn->pid, path, spawn->actions, &attr, argv, envp);
    posix_spawnattr_destroy(&attr);
    return err;
}

const char *s32_runtime_path(void)
{
    static char path[PATH_MAX];
    uint32_t size = sizeof(path);
    return _NSGetExecutablePath(path, &size) ? NULL : path;
}

/* A program that fails to start another one often ends without a word. */
void s32_not_started(const char *path, const char *why)
{
    static char told[16][256];
    static unsigned count;
    if (!path || !*path) path = "a program without a name";
    unsigned k = 0;
    while (k < count && strncmp(told[k], path, sizeof(told[k]) - 1)) ++k;
    if (k < count || count == 16) return;
    snprintf(told[count++], sizeof(told[0]), "%s", path);
    const char *kind = loader_foreign_code(path);
    if (kind && !strcmp(kind, "PowerPC")) s32_warn("could not start %s: it is a PowerPC program, and 32Silicon runs Intel programs only", path);
    else s32_warn("could not start %s: %s", path, why);
}

static int launch_one(const char *path, char **argv, char **envp, struct spawn *spawn)
{
    const char *kind = spawn ? NULL : loader_foreign_code(path);
    if (!spawn && (!kind || strcmp(kind, "PowerPC"))) s32_record_exec(path);
    if (!run_i386(path, spawn)) return host_launch(path, argv, envp, spawn);
    if (access(path, X_OK)) return errno;
    char *runtime = (char *)s32_runtime_path();
    if (!runtime) return ENAMETOOLONG;
    char program[PATH_MAX + 32], *alone[] = {(char *)path, NULL};
    if (snprintf(program, sizeof(program), "S32_CHILD_PROGRAM=%s", path) >= (int)sizeof(program)) return ENAMETOOLONG;
    char **env = child_environment(envp, cpu_current_kind() == CPU_COMPAT32 ? "S32_CHILD_CPU=compat32" : "S32_CHILD_CPU=interp", program);
    int err = env ? spawn_runtime(runtime, argv[0] ? argv : alone, env, spawn) : ENOMEM;
    free_environment(env);
    return err;
}

int s32_is_guest_program(const char *path) { return run_i386(path, NULL); }

/* Arguments for /usr/bin/env that run an i386 tool: whoever starts a tool as root passes on arguments, but no environment.
   Root writes no log, which would leave its file in the user's folder. */
char **s32_tool_arguments(const char *path, char **args)
{
    static char *none[] = {NULL};
    const char *runtime = s32_runtime_path();
    char *program = NULL, *name = NULL;
    size_t set = 0, given = 0;
    if (!runtime || strchr(runtime, '=')) return NULL;
    if (asprintf(&program, "S32_CHILD_PROGRAM=%s", path) < 0 || asprintf(&name, "S32_CHILD_NAME=%s", path) < 0) return NULL;
    char **settings = child_environment(none, cpu_current_kind() == CPU_COMPAT32 ? "S32_CHILD_CPU=compat32" : "S32_CHILD_CPU=interp", program);
    if (!settings) return NULL;
    while (settings[set]) ++set;
    while (args[given]) ++given;
    char **out = calloc(set + given + 4, sizeof(*out));
    if (out) {
        size_t n = 0;
        for (size_t k = 0; k < set; ++k) out[n++] = strdup(settings[k]);
        out[n++] = strdup("S32_NO_LOG_FILE=1");
        out[n++] = strdup(name);
        out[n++] = strdup(runtime);
        for (size_t k = 0; k < given; ++k) out[n++] = strdup(args[k]);
    }
    free_environment(settings);
    free(program);
    free(name);
    return out;
}

/* One word of a shell command. known is 0 for what only the shell can know the value of. */
static const char *shell_word(const char *at, char out[PATH_MAX], int *known)
{
    size_t n = 0;
    char quote = 0;
    *known = 1;
    for (; *at && (quote || !strchr(" \t\n;&|()<>", *at)); ++at) {
        char c = *at;
        if (quote ? c == quote : c == '\'' || c == '"') {
            quote = quote ? 0 : c;
            continue;
        }
        if (quote != '\'' && !strncmp(at, "\\\n", 2)) {
            ++at;
            continue;
        }
        if (quote != '\'' && (c == '$' || c == '`')) *known = 0;
        if (!quote && (strchr("*?[{", c) || (c == '~' && !n))) *known = 0;
        if (c == '\\' && quote != '\'' && at[1] && (!quote || strchr("$`\"\\", at[1]))) c = *++at;
        if (n + 1 < PATH_MAX) out[n++] = c;
    }
    out[n] = 0;
    return at;
}

static void put_quoted(FILE *f, const char *text)
{
    fputc('\'', f);
    for (; *text; ++text) *text == '\'' ? fputs("'\\''", f) : fputc(*text, f);
    fputs("' ", f);
}

static int unprepared(const char *folder, const char *word)
{
    char path[PATH_MAX], image[PATH_MAX];
    if (!strchr(word, '/') || (!folder && word[0] != '/')) return 0;
    int length = word[0] == '/' ? snprintf(path, PATH_MAX, "%s", word) : snprintf(path, PATH_MAX, "%s/%s", folder, word);
    return length < PATH_MAX && !launch_wrapped_image(path, image) && run_i386(path, NULL);
}

/* What the shell knows at one place of a command. Parentheses have a separate one, which ends with them. */
struct shell_place {
    char folder[PATH_MAX];
    int known, starts, enters; /* known: the folder. starts: a command's name comes next. enters: a folder does */
};

struct shell_text {
    char end[256];
    int tabs;
};

/* the lines that follow a command with <<END, up to the one with that word */
static const char *shell_text_end(const char *at, const struct shell_text *text)
{
    while (*at) {
        const char *line = at + (text->tabs ? strspn(at, "\t") : 0);
        size_t length = strcspn(line, "\n");
        at = line + length + (line[length] != 0);
        if (length == strlen(text->end) && !strncmp(line, text->end, length)) break;
    }
    return at;
}

static void enter_folder(struct shell_place *here, const char *word, int known)
{
    here->enters = here->starts = 0;
    if (!known || !word[0] || word[0] == '-') here->known = 0;
    else if (word[0] == '/') snprintf(here->folder, sizeof(here->folder), "%s", word);
    else if (here->known)
        here->known = strlcat(here->folder, "/", PATH_MAX) < PATH_MAX && strlcat(here->folder, word, PATH_MAX) < PATH_MAX;
}

static int before_command(const char *word)
{
    static const char *const words[] = {"exec", "nohup", "command", "env", "nice", "time", "!", "{", "if", "then", "elif", "else", "while", "until", "do"};
    for (size_t k = 0; k < sizeof(words) / sizeof(words[0]); ++k)
        if (!strcmp(word, words[k])) return 1;
    return word[strcspn(word, "=/")] == '=';
}

/* The rest of an hdiutil command says itself whether the Finder is to show the disk */
static int shows_disk(const char *at)
{
    char word[PATH_MAX];
    int known;
    while (*at && !strchr("\n;&|()", *at)) {
        const char *begin = at;
        at = shell_word(at, word, &known);
        if (!strncmp(word, "-autoopen", 9) || !strcmp(word, "-nobrowse")) return 1;
        if (at == begin) ++at;
    }
    return 0;
}

/* The folder that an hdiutil command mounts a disk at, if it names a whole path, and the file with its answer */
int s32_attached_disk(const char *command, char *folder, char *answer)
{
    char word[PATH_MAX];
    int known, tool = 0, attaches = 0, takes_folder = 0;
    folder[0] = answer[0] = 0;
    for (const char *at = command; *at;) {
        const size_t between = strspn(at, " \t\n;&|()<>");
        const char *output = memchr(at, '>', between), *begin = at + between;
        if (output && output == at && at > command && at[-1] == '2') output = NULL;
        at = shell_word(begin, word, &known);
        if (output && known && word[0] == '/' && strncmp(word, "/dev/", 5)) strcpy(answer, word);
        else if (takes_folder && known && word[0] == '/') strcpy(folder, word);
        if (tool && (!strcmp(word, "attach") || !strcmp(word, "mount"))) attaches = 1;
        tool = !strcmp(word, "hdiutil") || !strcmp(word, "/usr/bin/hdiutil");
        takes_folder = !strcmp(word, "-mountpoint");
        if (at == begin && *at) ++at;
    }
    return attaches && folder[0];
}

/* A shell can't start an i386 program that was not there when the app was prepared, such as one that another has just unpacked.
   The command with the runtime before each of those, or NULL when it has none. The runtime gets the name as it stands there and
   looks for it itself, because only the shell knows which folder it is in by then: a cd may fail or never be reached.
   A disk image is attached without its Finder window. Mini Ninjas attaches its data as it starts, and the window that opens
   makes the Finder the active program: the game leaves full screen and waits until it is clicked in the Dock. macOS 27 opens it despite -noautoopen. */
char *s32_shell_command(const char *command)
{
    static char *none[] = {NULL};
    enum { DEEPEST = 12, MOST_TEXTS = 4 };
    struct shell_place outer[DEEPEST], here = {.starts = 1};
    struct shell_text texts[MOST_TEXTS];
    char *out = NULL, word[PATH_MAX], first[PATH_MAX], *start = getcwd(first, sizeof(first));
    size_t size;
    int depth = 0, waiting = 0, changed = 0, clear = 1, images = 0, known;
    FILE *f = command ? open_memstream(&out, &size) : NULL;
    if (!f) return NULL;
    if (start) strcpy(here.folder, start), here.known = 1;
    for (const char *at = command; clear && *at;) {
        const char *begin = at;
        if (*at == '<' || *at == '>' || !strncmp(at, "&>", 2)) {
            int text = !strncmp(at, "<<", 2) && at[2] != '<';
            at += strspn(at, "&<>");
            int tabs = text && *at == '-';
            if (tabs || *at == '|') ++at;
            at += strspn(at, " \t");
            at = shell_word(at, word, &known);
            if (text) {
                clear = waiting < MOST_TEXTS && strlen(word) < sizeof(texts[0].end);
                if (clear) texts[waiting].tabs = tabs, strcpy(texts[waiting++].end, word);
            }
        } else if (*at == '(') {
            clear = depth < DEEPEST;
            if (clear) outer[depth++] = here;
            here.starts = 1;
            ++at;
        } else if (*at == ')') {
            if (depth) here = outer[--depth];
            ++at;
        } else if (strchr("\n;&|", *at)) {
            if (here.enters) enter_folder(&here, "", 0);
            here.starts = 1;
            int line = *at++ == '\n';
            for (int k = 0; line && k < waiting; ++k) at = shell_text_end(at, &texts[k]);
            if (line) waiting = 0;
        } else if (*at == ' ' || *at == '\t') {
            ++at;
        } else if (!strncmp(at, "\\\n", 2)) {
            at += 2;
        } else if (*at == '#') {
            at += strcspn(at, "\n");
        } else {
            at = shell_word(begin, word, &known);
            int attaches = images && (!strcmp(word, "attach") || !strcmp(word, "mount")) && !shows_disk(at);
            images = here.starts && (!strcmp(word, "hdiutil") || !strcmp(word, "/usr/bin/hdiutil"));
            if (attaches) {
                fwrite(begin, 1, (size_t)(at - begin), f);
                fputs(" -nobrowse", f);
                changed = 1;
                continue;
            } else if (here.enters) {
                enter_folder(&here, word, known);
            } else if (here.starts && !strcmp(word, "cd")) {
                here.enters = 1;
            } else if (here.starts && !strcmp(word, "case")) {
                clear = 0; /* its patterns look like commands */
            } else if (here.starts && known && (unprepared(here.known ? here.folder : NULL, word) || unprepared(start, word))) {
                char **before = s32_tool_arguments(word, none);
                fputs("/usr/bin/env ", f);
                for (char **item = before; item && *item; ++item) {
                    if (strcmp(*item, "S32_NO_LOG_FILE=1") || getenv("S32_NO_LOG_FILE")) put_quoted(f, *item);
                    free(*item);
                }
                if (before) changed = 1;
                else clear = 0;
                free(before);
                here.starts = 0;
                continue;
            } else if (here.starts && !before_command(word) && !(strchr("<>", *at) && *at && strspn(word, "0123456789") == strlen(word))) {
                here.starts = 0;
            }
        }
        fwrite(begin, 1, (size_t)(at - begin), f);
    }
    fclose(f);
    if (changed && clear) return out;
    free(out);
    return NULL;
}

static struct {
    pthread_mutex_t lock;
    pid_t pids[64];
} started = {.lock = PTHREAD_MUTEX_INITIALIZER};

static int note_started(pid_t from, pid_t to)
{
    int found = 0;
    pthread_mutex_lock(&started.lock);
    for (int k = 0; k < 64 && !found; ++k) {
        if (started.pids[k] != from) continue;
        started.pids[k] = to;
        found = 1;
    }
    pthread_mutex_unlock(&started.lock);
    return found;
}

int s32_started_program(pid_t pid, int signal)
{
    int found = 0;
    pthread_mutex_lock(&started.lock);
    for (int k = 0; k < 64 && pid > 0 && !found; ++k) found = started.pids[k] == pid;
    if (found) found = !kill(pid, signal);
    pthread_mutex_unlock(&started.lock);
    return found;
}

int s32_start_program(const char *path, char **argv, char **envp, pid_t *pid)
{
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETPGROUP);
    posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addinherit_np(&actions, 1);
    posix_spawn_file_actions_addinherit_np(&actions, 2);
    posix_spawn_file_actions_addchdir_np(&actions, "/");
    struct spawn spawn = {.actions = &actions, .attr = &attr};
    int err = launch_one(path, argv, envp, &spawn);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    if (err) return err;
    *pid = spawn.pid;
    note_started(0, spawn.pid);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_BACKGROUND, 0), ^{
        int status;
        siginfo_t info;
        waitid(P_PID, (id_t)spawn.pid, &info, WEXITED | WNOWAIT); // nobody else can have its number until waitpid
        note_started(spawn.pid, 0);
        waitpid(spawn.pid, &status, 0);
    });
    return 0;
}

static const char *search_path(void)
{
    const char *path = getenv("PATH");
    return path ? path : "/usr/bin:/bin";
}

static int launch_search(const char *file, const char *paths, char **argv, char **envp, struct spawn *spawn)
{
    if (!file || !*file) return ENOENT;
    if (strchr(file, '/')) paths = NULL;
    int denied = 0;
    do {
        char candidate[PATH_MAX];
        const char *path = file;
        if (paths) {
            const char *dir = paths;
            size_t length = strcspn(dir, ":");
            paths = dir[length] ? dir + length + 1 : NULL;
            if (length >= sizeof(candidate) ||
                snprintf(candidate, sizeof(candidate), "%.*s/%s", length ? (int)length : 1,
                         length ? dir : ".", file) >= (int)sizeof(candidate)) continue;
            path = candidate;
        }
        int err = launch_one(path, argv, envp, spawn);
        if (err == ENOEXEC) {
            size_t n = 0;
            while (argv[n]) ++n;
            char **shell = calloc(n + 3, sizeof(char *));
            if (!shell) return ENOMEM;
            shell[0] = "sh";
            shell[1] = (char *)path;
            for (size_t k = 1; k < n; ++k) shell[k + 1] = argv[k];
            err = host_launch("/bin/sh", shell, envp, spawn);
            free(shell);
            return err;
        }
        if (path == file) return err;
        if (err == EACCES) denied = 1;
        else if (err != ENOENT && err != ENOTDIR) return err;
    } while (paths);
    return denied ? EACCES : ENOENT;
}

static void launch(struct gcall *c, struct spawn *spawn, uint32_t args, char **envp, const char *paths)
{
    const char *file = AS(c, spawn ? 1 : 0);
    int inherit = envp == environ;
    char **argv = envp ? host_vector(args) : NULL;
    int err = errno;
    if (argv && envp) {
        if (!file) err = EFAULT;
        else if (paths) err = launch_search(file, paths, argv, envp, spawn);
        else err = launch_one(file, argv, envp, spawn);
    }
    if (err && !spawn) s32_record_exec(NULL);
    if (err) s32_not_started(file, strerror(err));
    free(argv);
    if (!inherit) free(envp);
    if (spawn) {
        if (!err && A(c, 0)) gw32(A(c, 0), (uint32_t)spawn->pid);
        R32(c, (uint32_t)bridge_errno_to_guest(err));
    } else {
        guest_set_errno(err);
        R32(c, (uint32_t)-1);
    }
}

BRIDGE(b_execve) { launch(c, NULL, A(c, 1), host_vector(A(c, 2)), NULL); }
BRIDGE(b_execv) { launch(c, NULL, A(c, 1), environ, NULL); }
BRIDGE(b_execvp) { launch(c, NULL, A(c, 1), environ, search_path()); }
BRIDGE(b_execvP) { launch(c, NULL, A(c, 2), environ, AS(c, 1) ? AS(c, 1) : ""); }
BRIDGE(b_execl) { launch(c, NULL, c->sp + 8, environ, NULL); }
BRIDGE(b_execlp) { launch(c, NULL, c->sp + 8, environ, search_path()); }

BRIDGE(b_execle)
{
    uint32_t end = c->sp + 8;
    while (gr32(end)) end += 4;
    launch(c, NULL, c->sp + 8, host_vector(gr32(end + 4)), NULL);
}

enum spawn_kind { SPAWN_ACTIONS = 0x53334641, SPAWN_ATTR = 0x53334154 };

struct spawn_object {
    enum spawn_kind kind;
    union {
        posix_spawn_file_actions_t actions;
        posix_spawnattr_t attr;
    };
};

static struct spawn_object *spawn_object(uint32_t p, enum spawn_kind kind)
{
    uint32_t h = p ? gr32(p) : 0;
    struct spawn_object *o = handle_is_opaque(h) ? handle_host(h) : NULL;
    return o && o->kind == kind ? o : NULL;
}

static int spawn_init(uint32_t p, enum spawn_kind kind)
{
    if (!p) return EINVAL;
    struct spawn_object *o = calloc(1, sizeof(*o));
    if (!o) return ENOMEM;
    o->kind = kind;
    int err = kind == SPAWN_ACTIONS ? posix_spawn_file_actions_init(&o->actions) : posix_spawnattr_init(&o->attr);
    if (err) free(o);
    else gw32(p, handle_for_opaque(o));
    return err;
}

static int spawn_destroy(uint32_t p, enum spawn_kind kind)
{
    struct spawn_object *o = spawn_object(p, kind);
    if (!o) return EINVAL;
    int err = kind == SPAWN_ACTIONS ? posix_spawn_file_actions_destroy(&o->actions) : posix_spawnattr_destroy(&o->attr);
    if (!err) {
        handle_drop(gr32(p));
        gw32(p, 0);
        free(o);
    }
    return err;
}

BRIDGE(b_actions_init) { R32(c, spawn_init(A(c, 0), SPAWN_ACTIONS)); }
BRIDGE(b_actions_destroy) { R32(c, spawn_destroy(A(c, 0), SPAWN_ACTIONS)); }
BRIDGE(b_attr_init) { R32(c, spawn_init(A(c, 0), SPAWN_ATTR)); }
BRIDGE(b_attr_destroy) { R32(c, spawn_destroy(A(c, 0), SPAWN_ATTR)); }

BRIDGE(b_actions_addopen)
{
    struct spawn_object *o = spawn_object(A(c, 0), SPAWN_ACTIONS);
    R32(c, o && A(c, 2) ? posix_spawn_file_actions_addopen(&o->actions, (int)A(c, 1), AS(c, 2),
                                                           (int)A(c, 3), (mode_t)A(c, 4)) : EINVAL);
}

BRIDGE(b_actions_addclose)
{
    struct spawn_object *o = spawn_object(A(c, 0), SPAWN_ACTIONS);
    R32(c, o ? posix_spawn_file_actions_addclose(&o->actions, (int)A(c, 1)) : EINVAL);
}

BRIDGE(b_actions_adddup2)
{
    struct spawn_object *o = spawn_object(A(c, 0), SPAWN_ACTIONS);
    R32(c, o ? posix_spawn_file_actions_adddup2(&o->actions, (int)A(c, 1), (int)A(c, 2)) : EINVAL);
}

BRIDGE(b_actions_addinherit)
{
    struct spawn_object *o = spawn_object(A(c, 0), SPAWN_ACTIONS);
    R32(c, o ? posix_spawn_file_actions_addinherit_np(&o->actions, (int)A(c, 1)) : EINVAL);
}

#define ATTR_CALL(name, arg) \
    BRIDGE(b_attr_##name) \
    { \
        struct spawn_object *o = spawn_object(A(c, 0), SPAWN_ATTR); \
        R32(c, o ? posix_spawnattr_##name(&o->attr, arg) : EINVAL); \
    }
ATTR_CALL(getflags, AP(c, 1))
ATTR_CALL(setflags, (short)A(c, 1))
ATTR_CALL(getpgroup, AP(c, 1))
ATTR_CALL(setpgroup, (pid_t)A(c, 1))
ATTR_CALL(getsigmask, AP(c, 1))
ATTR_CALL(setsigmask, AP(c, 1))
ATTR_CALL(getsigdefault, AP(c, 1))
ATTR_CALL(setsigdefault, AP(c, 1))
ATTR_CALL(set_qos_class_np, (qos_class_t)A(c, 1))
ATTR_CALL(get_qos_class_np, AP(c, 1))
#undef ATTR_CALL

static void spawn_binpref(struct gcall *c, int set)
{
    struct spawn_object *o = spawn_object(A(c, 0), SPAWN_ATTR);
    size_t count = 0;
    int err = EINVAL;
    if (o && (A(c, 2) || !A(c, 1))) {
        if (set) err = posix_spawnattr_setbinpref_np(&o->attr, A(c, 1), AP(c, 2), &count);
        else err = posix_spawnattr_getbinpref_np(&o->attr, A(c, 1), AP(c, 2), &count);
    }
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)count);
    R32(c, err);
}

BRIDGE(b_attr_setbinpref) { spawn_binpref(c, 1); }
BRIDGE(b_attr_getbinpref) { spawn_binpref(c, 0); }

static void spawn_call(struct gcall *c, int search)
{
    struct spawn_object *actions = spawn_object(A(c, 2), SPAWN_ACTIONS);
    struct spawn_object *attr = spawn_object(A(c, 3), SPAWN_ATTR);
    if ((A(c, 2) && !actions) || (A(c, 3) && !attr)) {
        R32(c, EINVAL);
        return;
    }
    struct spawn s = {0};
    if (actions) s.actions = &actions->actions;
    if (attr) {
        size_t count;
        s.attr = &attr->attr;
        posix_spawnattr_getbinpref_np(s.attr, 4, s.pref, &count);
    }
    launch(c, &s, A(c, 4), host_vector(A(c, 5)), search ? search_path() : NULL);
}

BRIDGE(b_spawn) { spawn_call(c, 0); }
BRIDGE(b_spawnp) { spawn_call(c, 1); }

BRIDGE(b_times)
{
    struct tms t;
    clock_t r = times(&t);
    if (r == (clock_t)-1) {
        guest_set_errno(errno);
        R32(c, (uint32_t)-1);
        return;
    }
    if (A(c, 0)) {
        uint32_t words[4] = {(uint32_t)t.tms_utime, (uint32_t)t.tms_stime, (uint32_t)t.tms_cutime, (uint32_t)t.tms_cstime};
        memcpy(AP(c, 0), words, sizeof(words));
    }
    R32(c, (uint32_t)r);
}

BRIDGE(b_sandbox_init)
{
    static int warned;
    if (!warned++) s32_warn("sandbox_init: the guest's sandbox profile is not applied");
    if (A(c, 3)) gw32(A(c, 3), 0);
    R32(c, 0);
}

BRIDGE(b_sandbox_free_error)
{
    if (A(c, 0)) gfree(A(c, 0));
}

static const struct bridge_def defs[] = {
    BFN("_alarm", b_alarm),
    BFN("_times", b_times),
    BFN("_sandbox_init", b_sandbox_init),
    BFN("_sandbox_free_error", b_sandbox_free_error),
    BFN("_ualarm", b_ualarm),
    BFN("_setitimer", b_setitimer),
    BFN("_getitimer", b_getitimer),
    BFN("_adjtime", b_adjtime),
    BFN("_settimeofday", b_settimeofday),
    BFN("_wait3", b_wait3),
    BFN("_wait4", b_wait4),
    BFN("_waitid", b_waitid),
    BFN("_pselect", b_pselect),
    BFN("_vfork", b_vfork),
    BFN("_daemon", b_daemon),
    BFN("_posix_spawn", b_spawn),
    BFN("_posix_spawnp", b_spawnp),
    BFN("_posix_spawn_file_actions_init", b_actions_init),
    BFN("_posix_spawn_file_actions_destroy", b_actions_destroy),
    BFN("_posix_spawn_file_actions_addopen", b_actions_addopen),
    BFN("_posix_spawn_file_actions_addclose", b_actions_addclose),
    BFN("_posix_spawn_file_actions_adddup2", b_actions_adddup2),
    BFN("_posix_spawn_file_actions_addinherit_np", b_actions_addinherit),
    BFN("_posix_spawnattr_init", b_attr_init),
    BFN("_posix_spawnattr_destroy", b_attr_destroy),
    BFN("_posix_spawnattr_getflags", b_attr_getflags),
    BFN("_posix_spawnattr_setflags", b_attr_setflags),
    BFN("_posix_spawnattr_getpgroup", b_attr_getpgroup),
    BFN("_posix_spawnattr_setpgroup", b_attr_setpgroup),
    BFN("_posix_spawnattr_getsigmask", b_attr_getsigmask),
    BFN("_posix_spawnattr_setsigmask", b_attr_setsigmask),
    BFN("_posix_spawnattr_getsigdefault", b_attr_getsigdefault),
    BFN("_posix_spawnattr_setsigdefault", b_attr_setsigdefault),
    BFN("_posix_spawnattr_set_qos_class_np", b_attr_set_qos_class_np),
    BFN("_posix_spawnattr_get_qos_class_np", b_attr_get_qos_class_np),
    BFN("_posix_spawnattr_setbinpref_np", b_attr_setbinpref),
    BFN("_posix_spawnattr_getbinpref_np", b_attr_getbinpref),
    BFN("_execve", b_execve),
    BFN("_execv", b_execv),
    BFN("_execvp", b_execvp),
    BFN("_execvP", b_execvP),
    BFN("_execl", b_execl),
    BFN("_execlp", b_execlp),
    BFN("_execle", b_execle),
};

void bridge_process_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
