#include "call.h"
#include "load.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <paths.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern char **environ;

/* Programs that the program starts: those for Intel only run here as well, the others as they are. */

enum { NO_RANDOM_ADDRESSES = 0x0100, OURS = 5 };

static uint64_t argument(const struct x64_cpu *c, unsigned n)
{
    static const uint8_t from[] = {X_RDI, X_RSI, X_RDX, X_RCX, X_R8, X_R9};
    return n < 6 ? c->r[from[n]] : ((const uint64_t *)c->r[X_RSP])[n - 5];
}

static int give(struct x64_cpu *c, int64_t value)
{
    c->r[X_RAX] = (uint64_t)value;
    return 0;
}

enum { INTEL = 1, ARM = 2 };

static int made_for(const char *path)
{
    union {
        struct mach_header_64 one;
        struct fat_header many;
        uint8_t bytes[4096];
    } head = {0};
    int file = open(path, O_RDONLY | O_CLOEXEC), found = 0;
    if (file < 0) return 0;
    ssize_t size = read(file, &head, sizeof(head));
    close(file);
    if (size < (ssize_t)sizeof(head.one)) return 0;
    if (head.one.magic == MH_MAGIC_64) return head.one.filetype != MH_EXECUTE ? 0 : head.one.cputype == CPU_TYPE_X86_64 ? INTEL : ARM;
    if (head.many.magic != FAT_CIGAM) return 0;
    const struct fat_arch *arch = (const void *)(&head.many + 1);
    for (uint32_t k = 0; k < OSSwapBigToHostInt32(head.many.nfat_arch) && (const uint8_t *)(arch + k + 1) <= head.bytes + size; ++k) {
        cpu_type_t type = (cpu_type_t)OSSwapBigToHostInt32((uint32_t)arch[k].cputype);
        found |= type == CPU_TYPE_X86_64 ? INTEL : type == CPU_TYPE_ARM64 ? ARM : 0;
    }
    return found;
}

int x64_is_intel(const char *path) { return made_for(path) == INTEL; }

/* The program asks for Intel's half of a program that has both. The system's do the same as arm64. */
static int wants_intel(const posix_spawnattr_t *attributes, const char *path)
{
    static const char *const system[] = {"/bin/", "/sbin/", "/usr/bin/", "/usr/sbin/", "/usr/libexec/", "/System/"};
    cpu_type_t wanted[4] = {0};
    size_t types = 0;
    if (!attributes || posix_spawnattr_getbinpref_np(attributes, 4, wanted, &types) || !types || wanted[0] != CPU_TYPE_X86_64) return 0;
    for (unsigned k = 0; k < sizeof(system) / sizeof(system[0]); ++k) if (!strncmp(path, system[k], strlen(system[k]))) return 0;
    return made_for(path) & INTEL;
}

static int spawn_as_arm(pid_t *pid, const char *program, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attributes, char *const *argv, char *const *envp,
                        int (*with)(pid_t *, const char *, const posix_spawn_file_actions_t *, const posix_spawnattr_t *, char *const *, char *const *))
{
    cpu_type_t wanted[4], arm = CPU_TYPE_ARM64;
    size_t types = 0, set;
    if (attributes) posix_spawnattr_getbinpref_np(attributes, 4, wanted, &types);
    if (types) posix_spawnattr_setbinpref_np((posix_spawnattr_t *)attributes, 1, &arm, &set);
    int error = with(pid, program, actions, attributes, argv, envp);
    if (types) posix_spawnattr_setbinpref_np((posix_spawnattr_t *)attributes, types, wanted, &set);
    return error;
}

/* The first line of a script: 1, and what is started for it */
static int script(const char *path, char *program, char *option)
{
    char line[PATH_MAX];
    int file = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t size = file < 0 ? -1 : read(file, line, sizeof(line) - 1);
    if (file >= 0) close(file);
    if (size < 3 || line[0] != '#' || line[1] != '!') return 0;
    line[size] = '\0';
    line[strcspn(line, "\n")] = '\0';
    char *from = line + 2 + strspn(line + 2, " \t"), *end = from + strcspn(from, " \t"), *rest = end + strspn(end, " \t");
    snprintf(option, PATH_MAX, "%s", rest);
    *end = '\0';
    snprintf(program, PATH_MAX, "%s", from);
    return 1;
}

static int brings_swift(const char *program)
{
    char path[PATH_MAX];
    const char *name = strrchr(program, '/');
    snprintf(path, sizeof(path), "%.*s/../Frameworks/libswiftCore.dylib", name ? (int)(name - program) : 1, name ? program : ".");
    return !access(path, F_OK);
}

/* posix_spawn for an Intel program. It needs its addresses, where macOS may have put something else, and the frameworks look
   at the arguments and at the program's bundle before main runs. */
int x64_start(pid_t *pid, const char *program, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attributes, short more, char *const *argv, char *const *envp,
              const char *how)
{
    char here[PATH_MAX], full[PATH_MAX], text[OURS][PATH_MAX + 40];
    uint32_t size = sizeof(here);
    unsigned count = 0, added = 0;
    short flags = 0;
    posix_spawnattr_t plain;
    const char *home = NULL, *fixed = NULL;
    if (_NSGetExecutablePath(here, &size)) return ENAMETOOLONG;
    while (envp && envp[count]) ++count;
    char **all = malloc((count + OURS + 1) * sizeof(*all));
    unsigned kept = 0;
    for (unsigned k = 0; k < count; ++k) {
        if (!strncmp(envp[k], "HOME=", 5)) home = envp[k] + 5;
        if (!strncmp(envp[k], "CFFIXED_USER_HOME=", 18)) fixed = envp[k];
        all[kept++] = envp[k];
    }
    snprintf(text[added++], sizeof(text[0]), "X64_STARTED=%s", how);
    snprintf(text[added++], sizeof(text[0]), "X64_PROGRAM=%s", program);
    if (realpath(program, full)) snprintf(text[added++], sizeof(text[0]), "CFProcessPath=%s", full);
    if (home && home[0] && !fixed) snprintf(text[added++], sizeof(text[0]), "CFFIXED_USER_HOME=%s", home);
    if (brings_swift(program)) snprintf(text[added++], sizeof(text[0]), "OBJC_DISABLE_TAGGED_POINTERS=YES");
    for (unsigned k = 0; k < added; ++k) all[kept++] = text[k];
    all[kept] = NULL;
    if (!attributes) {
        posix_spawnattr_init(&plain);
        attributes = &plain;
    }
    posix_spawnattr_getflags(attributes, &flags);
    posix_spawnattr_setflags((posix_spawnattr_t *)attributes, (short)(flags | more | NO_RANDOM_ADDRESSES));
    int error = spawn_as_arm(pid, here, actions, attributes, argv, all, posix_spawn);
    posix_spawnattr_setflags((posix_spawnattr_t *)attributes, flags);
    if (attributes == &plain) posix_spawnattr_destroy(&plain);
    free(all);
    return error;
}

void x64_started(const char *program)
{
    static const char *const names[] = {"X64_STARTED", "X64_PROGRAM", "CFProcessPath"};
    for (unsigned k = 0; k < sizeof(names) / sizeof(names[0]); ++k) unsetenv(names[k]);
    if (brings_swift(program)) unsetenv("OBJC_DISABLE_TAGGED_POINTERS");
}

/* 1: it is one for us, and *error is what has come of it */
static int start_intel(pid_t *pid, const char *path, const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attributes, short more, char *const *argv, char *const *envp,
                       int *error)
{
    char program[PATH_MAX], option[PATH_MAX];
    if (!path || access(path, X_OK)) return 0;
    if (x64_is_intel(path) || wants_intel(attributes, path)) {
        *error = x64_start(pid, path, actions, attributes, more, argv, envp, "run");
        return 1;
    }
    if (!script(path, program, option) || !x64_is_intel(program)) return 0;
    unsigned count = 0, n = 0;
    while (argv && argv[count]) ++count;
    char **longer = malloc((count + 4) * sizeof(*longer));
    longer[n++] = program;
    if (option[0]) longer[n++] = option;
    longer[n++] = (char *)path;
    for (unsigned k = 1; k < count; ++k) longer[n++] = argv[k];
    longer[n] = NULL;
    *error = x64_start(pid, program, actions, attributes, more, longer, envp, "run");
    free(longer);
    return 1;
}

static const char *search(const char *file, const char *folders, char *found)
{
    if (!file || !*file || strchr(file, '/')) return file;
    for (const char *p = folders ? folders : _PATH_DEFPATH, *end; ; p = end + 1) {
        struct stat s;
        end = p + strcspn(p, ":");
        snprintf(found, PATH_MAX, "%.*s/%s", end > p ? (int)(end - p) : 1, end > p ? p : ".", file);
        if (!access(found, X_OK) && !stat(found, &s) && S_ISREG(s.st_mode)) return found;
        if (!*end) return file;
    }
}

static int run_exec(const char *path, char *const *argv, char *const *envp)
{
    int error;
    if (!start_intel(NULL, path, NULL, NULL, POSIX_SPAWN_SETEXEC, argv, envp, &error)) return execve(path, argv, envp);
    errno = error;
    return -1;
}

static int run_search(const char *file, const char *folders, char *const *argv)
{
    char found[PATH_MAX];
    const char *path = search(file, folders, found);
    int error;
    if (!start_intel(NULL, path, NULL, NULL, POSIX_SPAWN_SETEXEC, argv, environ, &error)) return execvP(file, folders ? folders : _PATH_DEFPATH, argv);
    errno = error;
    return -1;
}

static int do_execve(struct x64_cpu *c) { return give(c, run_exec((const char *)argument(c, 0), (char **)argument(c, 1), (char **)argument(c, 2))); }
static int do_execv(struct x64_cpu *c) { return give(c, run_exec((const char *)argument(c, 0), (char **)argument(c, 1), environ)); }
static int do_execvp(struct x64_cpu *c) { return give(c, run_search((const char *)argument(c, 0), getenv("PATH"), (char **)argument(c, 1))); }
static int do_execvP(struct x64_cpu *c) { return give(c, run_search((const char *)argument(c, 0), (const char *)argument(c, 1), (char **)argument(c, 2))); }

static char **arguments(const struct x64_cpu *c, char *const **envp)
{
    unsigned count = 1;
    while (argument(c, count)) ++count;
    char **argv = malloc(count * sizeof(*argv));
    for (unsigned k = 0; k < count; ++k) argv[k] = (char *)argument(c, k + 1);
    if (envp) *envp = (char *const *)argument(c, count + 1);
    return argv;
}

static int do_execl(struct x64_cpu *c)
{
    char **argv = arguments(c, NULL);
    int result = run_exec((const char *)argument(c, 0), argv, environ);
    free(argv);
    return give(c, result);
}

static int do_execle(struct x64_cpu *c)
{
    char *const *envp, **argv = arguments(c, &envp);
    int result = run_exec((const char *)argument(c, 0), argv, envp);
    free(argv);
    return give(c, result);
}

static int do_execlp(struct x64_cpu *c)
{
    char **argv = arguments(c, NULL);
    int result = run_search((const char *)argument(c, 0), getenv("PATH"), argv);
    free(argv);
    return give(c, result);
}

static int spawn(struct x64_cpu *c, const char *path, int searched)
{
    pid_t *pid = (pid_t *)argument(c, 0);
    const posix_spawn_file_actions_t *actions = (const void *)argument(c, 2);
    const posix_spawnattr_t *attributes = (const void *)argument(c, 3);
    char *const *argv = (char *const *)argument(c, 4), *const *envp = (char *const *)argument(c, 5);
    int error;
    if (start_intel(pid, path, actions, attributes, 0, argv, envp, &error)) return give(c, error);
    path = (const char *)argument(c, 1);
    return give(c, spawn_as_arm(pid, path, actions, attributes, argv, envp, searched ? posix_spawnp : posix_spawn));
}

static int do_spawn(struct x64_cpu *c) { return spawn(c, (const char *)argument(c, 1), 0); }

static int do_spawnp(struct x64_cpu *c)
{
    char found[PATH_MAX];
    return spawn(c, search((const char *)argument(c, 1), getenv("PATH"), found), 1);
}

const struct x64_replacement x64_child_functions[] = {
    {"_execve", do_execve},
    {"_execv", do_execv},
    {"_execvp", do_execvp},
    {"_execvP", do_execvP},
    {"_execl", do_execl},
    {"_execle", do_execle},
    {"_execlp", do_execlp},
    {"_posix_spawn", do_spawn},
    {"_posix_spawnp", do_spawnp},
    {NULL, NULL},
};
