/* Finding and starting a Java, and the invocation interface. */
#include "java.h"
#include "../log.h"
#include "../record.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <libkern/OSByteOrder.h>
#include <limits.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct java_vm java;
static pthread_mutex_t start_lock = PTHREAD_MUTEX_INITIALIZER;

#define java_jvm(name, result, ...) ((result (*)(jenv, ##__VA_ARGS__))(*java.host)[J_##name])

/* What macOS puts at /usr/bin/java and /usr/libexec/java_home may ask the user to install Java, so the usual folders are
   searched here. */
#if defined(__arm64__)
enum { HOST_CPU = CPU_TYPE_ARM64 };
static const char processor[] = "Apple silicon (arm64)";
#else
enum { HOST_CPU = CPU_TYPE_X86_64 };
static const char processor[] = "Intel (x86_64)";
#endif

struct found {
    char library[PATH_MAX], other[PATH_MAX]; /* other: one for another processor */
    int major;
};

static int has_processor(const char *path)
{
    uint8_t bytes[4096];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, bytes, sizeof(bytes));
    close(fd);
    if (n < (ssize_t)sizeof(struct mach_header_64)) return 0;
    const struct mach_header_64 *mh = (const void *)bytes;
    if (mh->magic == MH_MAGIC_64) return mh->cputype == HOST_CPU;
    const struct fat_header *fat = (const void *)bytes;
    if (fat->magic != FAT_CIGAM) return 0;
    const struct fat_arch *arch = (const void *)(fat + 1);
    for (uint32_t k = 0; k < OSSwapBigToHostInt32(fat->nfat_arch) && (const uint8_t *)(arch + k + 1) <= bytes + n; ++k)
        if ((cpu_type_t)OSSwapBigToHostInt32((uint32_t)arch[k].cputype) == HOST_CPU) return 1;
    return 0;
}

/* JAVA_VERSION="1.8.0_392" is 8, "23.0.1" is 23 */
static int version_of(const char *home)
{
    char path[PATH_MAX], line[1024];
    snprintf(path, sizeof(path), "%s/release", home);
    FILE *f = fopen(path, "r");
    int major = 0;
    while (f && !major && fgets(line, sizeof(line), f)) {
        if (strncmp(line, "JAVA_VERSION=\"", 14)) continue;
        major = atoi(line + 14);
        if (major == 1) major = atoi(line + 16);
    }
    if (f) fclose(f);
    if (major) return major;
    const char *name = strstr(home, "/1.");
    return name ? atoi(name + 3) : 8;
}

/* The oldest one wins: the programs were made for Java 1.6 and older, and every version has left something out. */
static int consider(struct found *found, const char *folder)
{
    static const char *const inside[] = {"", "/Contents/Home", "/libexec/openjdk.jdk/Contents/Home"};
    static const char *const places[] = {"lib/server/libjvm.dylib", "jre/lib/server/libjvm.dylib", "../Libraries/libjvm.dylib"};
    for (unsigned h = 0; h < sizeof(inside) / sizeof(inside[0]); ++h) {
        for (unsigned p = 0; p < sizeof(places) / sizeof(places[0]); ++p) {
            char home[PATH_MAX], path[PATH_MAX];
            snprintf(home, sizeof(home), "%s%s", folder, inside[h]);
            snprintf(path, sizeof(path), "%s/%s", home, places[p]);
            if (access(path, R_OK)) continue;
            if (!has_processor(path)) {
                if (!found->other[0]) strlcpy(found->other, path, sizeof(found->other));
                continue;
            }
            int major = version_of(home);
            if (found->major && major >= found->major) return 1;
            found->major = major;
            strlcpy(found->library, path, sizeof(found->library));
            return 1;
        }
    }
    return 0;
}

static void consider_all(struct found *found, const char *home, const char *folder, const char *prefix)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s%s", home, folder);
    DIR *d = opendir(path);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        char one[PATH_MAX];
        if (e->d_name[0] == '.' || strncmp(e->d_name, prefix, strlen(prefix))) continue;
        if (snprintf(one, sizeof(one), "%s/%s", path, e->d_name) < (int)sizeof(one)) consider(found, one);
    }
    closedir(d);
}

static int find_java(struct found *found)
{
    memset(found, 0, sizeof(*found));
    const char *only = getenv("S32_JAVA"), *chosen = getenv("JAVA_HOME"), *user = getenv("HOME");
    if (only && *only) return consider(found, only) && found->major;
    if (chosen && *chosen && consider(found, chosen) && found->major) return 1;
    if (user && *user) {
        consider_all(found, user, "/Library/Java/JavaVirtualMachines", "");
        consider_all(found, user, "/.sdkman/candidates/java", "");
    }
    consider_all(found, "", "/Library/Java/JavaVirtualMachines", "");
    consider_all(found, "", "/System/Library/Java/JavaVirtualMachines", "");
    consider_all(found, "", "/opt/homebrew/opt", "openjdk");
    consider_all(found, "", "/usr/local/opt", "openjdk");
    consider(found, "/Library/Internet Plug-Ins/JavaAppletPlugin.plugin");
    return found->major != 0;
}

/* Options. */
struct option {
    const char *text;
    void *extra;
};

struct options {
    struct option *list;
    int count, room;
    char *class_path;   /* what the program gave */
    char *more_classes; /* from folders that a newer Java no longer looks in */
};

static void add(struct options *o, const char *text, void *extra)
{
    if (o->count == o->room) {
        o->room = o->room ? 2 * o->room : 32;
        o->list = realloc(o->list, (size_t)o->room * sizeof(*o->list));
        if (!o->list) s32_fatal("out of memory for Java's options");
    }
    o->list[o->count++] = (struct option){text, extra};
}

static char *format(const char *text, ...) __attribute__((format(printf, 1, 2)));
static char *format(const char *text, ...)
{
    va_list va;
    char *out = NULL;
    va_start(va, text);
    if (vasprintf(&out, text, va) < 0) s32_fatal("out of memory for Java's options");
    va_end(va);
    return out;
}

static const char *after(const char *text, const char *prefix)
{
    size_t n = strlen(prefix);
    return strncmp(text, prefix, n) ? NULL : text + n;
}

static void join(char **list, const char *part)
{
    char *longer = *list ? format("%s:%s", *list, part) : strdup(part);
    free(*list);
    *list = longer;
}

static void add_archives(struct options *o, const char *folders)
{
    char *copy = strdup(folders), *rest = copy;
    for (char *folder; (folder = strsep(&rest, ":"));) {
        DIR *d = *folder && !after(folder, "/System/") && !after(folder, "/Library/Java/") ? opendir(folder) : NULL;
        for (struct dirent *e; d && (e = readdir(d));) {
            const char *end = strrchr(e->d_name, '.');
            if (!end || (strcasecmp(end, ".jar") && strcasecmp(end, ".zip"))) continue;
            char *path = format("%s/%s", folder, e->d_name);
            join(&o->more_classes, path);
            free(path);
        }
        if (d) closedir(d);
    }
    free(copy);
}

/* without the archives that were Java's */
static char *own_classes(const char *list)
{
    static const char *const javas[] = {"rt.jar", "classes.jar", "ui.jar", "laf.jar", "sunrsasign.jar", "jsse.jar", "jce.jar", "charsets.jar",
                                        "dt.jar", "i18n.jar"};
    char *copy = strdup(list), *rest = copy, *out = NULL;
    for (char *part; (part = strsep(&rest, ":"));) {
        const char *slash = strrchr(part, '/'), *name = slash ? slash + 1 : part;
        int its = !*part || access(part, F_OK) != 0;
        for (unsigned k = 0; k < sizeof(javas) / sizeof(javas[0]); ++k) its |= !strcmp(name, javas[k]);
        if (!its) join(&out, part);
    }
    free(copy);
    return out;
}

static unsigned long long amount(const char *text)
{
    char *end;
    unsigned long long n = strtoull(text, &end, 10);
    int unit = tolower((unsigned char)*end);
    return unit == 'k' ? n << 10 : unit == 'm' ? n << 20 : unit == 'g' ? n << 30 : n;
}

/* An option of the program's for a Java of this version. What a newer one refuses would keep it from starting. */
static void add_programs(struct options *o, const char *text, int major)
{
    enum { LEAST_STACK = 1 << 20 };
    static const struct { const char *text; int from, whole; } gone[] = {
        {"-client", 0, 1}, {"-server", 0, 1}, {"-hotspot", 0, 1}, {"-classic", 0, 1}, {"-d32", 0, 1}, {"-d64", 0, 1}, {"-jvm", 0, 0},
        {"-Djava.home=", 0, 0}, {"-Xdock:", 0, 0}, {"-XstartOnFirstThread", 0, 1},
        {"-XX:PermSize=", 8, 0}, {"-XX:MaxPermSize=", 8, 0}, {"-Djava.endorsed.dirs=", 9, 0}, {"-Xincgc", 9, 1}, {"-Xconcgc", 9, 1},
        {"-Xrunhprof", 9, 0}, {"-Xprof", 9, 0}, {"-Xoptimize", 9, 0}, {"-Xusealtsigs", 9, 1}, {"-XX:+UseConcMarkSweepGC", 14, 1},
        {"-XX:+UseParNewGC", 9, 1}, {"-XX:+CMS", 14, 0}, {"-Djava.security.manager", 24, 0}};
    for (unsigned k = 0; k < sizeof(gone) / sizeof(gone[0]); ++k) {
        if (major < gone[k].from || (gone[k].whole ? strcmp(text, gone[k].text) != 0 : !after(text, gone[k].text))) continue;
        s32_note("Java %d has no option %s; it starts without it", major, text);
        return;
    }
    const char *value;
    if ((value = after(text, "-Djava.class.path="))) {
        free(o->class_path);
        o->class_path = strdup(value);
        return;
    }
    if (major >= 9 && (value = after(text, "-Djava.ext.dirs="))) {
        s32_note("Java %d has no extension folders; the archives in %s go into the class path", major, value);
        add_archives(o, value);
        return;
    }
    if (major >= 9 && ((value = after(text, "-Xbootclasspath/p:")) || (value = after(text, "-Xbootclasspath:")))) {
        char *classes = own_classes(value);
        s32_note("Java %d cannot put the classes of %s before the ones it has; they come after those", major, text);
        if (classes) add(o, format("-Xbootclasspath/a:%s", classes), NULL);
        free(classes);
        return;
    }
    if (((value = after(text, "-Xss")) && amount(value) < LEAST_STACK) ||
        ((value = after(text, "-XX:ThreadStackSize=")) && amount(value) << 10 < LEAST_STACK)) {
        s32_note("%s is too small a stack for 64-bit Java; its threads get 1 MB", text);
        add(o, "-Xss1m", NULL);
        return;
    }
    add(o, strdup(text), NULL);
}

/* The program's functions for messages and the end. Java calls them from the inside, on any thread and in states where a
   thread cannot run the program's code, so messages wait for the next call that comes back from Java. */
struct message {
    struct message *next;
    int error;
    char text[];
};
int java_messages;
static struct message *first_message, **last_message = &first_message;
static pthread_mutex_t message_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t print_hook, exit_hook, abort_hook;

static int print_from_java(FILE *file, const char *text, va_list va)
{
    char *line = NULL;
    int n = vasprintf(&line, text, va);
    struct message *m = n > 0 ? calloc(1, sizeof(*m) + (size_t)n + 1) : NULL;
    if (m) {
        m->error = file == stderr;
        memcpy(m->text, line, (size_t)n);
        pthread_mutex_lock(&message_lock);
        *last_message = m;
        last_message = &m->next;
        __atomic_store_n(&java_messages, 1, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&message_lock);
    }
    free(line);
    return n;
}

void java_tell(void)
{
    enum { FILE_SIZE = 88 };
    pthread_mutex_lock(&message_lock);
    struct message *m = first_message;
    first_message = NULL;
    last_message = &first_message;
    java_messages = 0;
    pthread_mutex_unlock(&message_lock);
    uint32_t files = m ? bridge_lookup("___sF") : 0;
    for (struct message *next; m; m = next) {
        next = m->next;
        uint32_t block = gcalloc(1, 16 + (uint32_t)strlen(m->text) + 1);
        gw32(block, block + 16);
        memcpy(g2h(block + 4), "%s", 3);
        strcpy(g2h(block + 16), m->text);
        const uint32_t args[3] = {files + FILE_SIZE * (m->error ? 2 : 1), block + 4, block};
        cpu_call(print_hook, args, 3);
        gfree(block);
        free(m);
    }
}

/* Java's code memory and the translator's are the same to a thread: writable or executable, both at once */
void java_make_executable(void)
{
#if defined(__arm64__)
    pthread_jit_write_protect_np(1);
#endif
}

static void end_from_java(int status)
{
    java_make_executable();
    if (!gthread_current()) gthread_attach_sized(1 << 20);
    if (java_messages) java_tell();
    const uint32_t code = (uint32_t)status;
    if (exit_hook) cpu_call(exit_hook, &code, 1);
    bridge_guest_exit_from(status, 0);
}

static void abort_from_java(void)
{
    java_make_executable();
    if (!gthread_current()) gthread_attach_sized(1 << 20);
    if (java_messages) java_tell();
    cpu_call(abort_hook, NULL, 0);
}

/* the options for the host's Java: the program's, and what makes a new one as open as those of the time */
static void make_options(struct options *o, uint32_t options, int count, int major)
{
    for (int k = 0; k < count; ++k) {
        const char *text = gp(gr32(options + 8 * (uint32_t)k));
        uint32_t function = gr32(options + 8 * (uint32_t)k + 4);
        if (!text) continue;
        if (!strcmp(text, "vfprintf")) {
            print_hook = function;
            if (function) add(o, "vfprintf", (void *)print_from_java);
        } else if (!strcmp(text, "exit")) {
            exit_hook = function;
        } else if (!strcmp(text, "abort")) {
            abort_hook = function;
            if (function) add(o, "abort", (void *)abort_from_java);
        } else {
            add_programs(o, text, major);
        }
    }
    add(o, "exit", (void *)end_from_java);
    if (o->more_classes) join(&o->class_path, o->more_classes);
    if (o->class_path) add(o, format("-Djava.class.path=%s", o->class_path), NULL);
    add(o, "-XX:+IgnoreUnrecognizedVMOptions", NULL);
    static const char *const opened[] = {"java.lang", "java.lang.reflect", "java.util", "java.io", "java.net", "java.text", "java.nio"};
    for (unsigned k = 0; major >= 16 && k < sizeof(opened) / sizeof(opened[0]); ++k)
        add(o, format("--add-opens=java.base/%s=ALL-UNNAMED", opened[k]), NULL);
#if defined(__x86_64__)
    add(o, "-XX:HeapBaseMinAddress=4g", NULL); /* below lies the program's memory */
#endif
    if (major >= 22) add(o, "--enable-native-access=ALL-UNNAMED", NULL);
}

static int supported(uint32_t version) { return version >= 0x00010002 && (version <= 0x0001ffff || version >= 0x00090000) && version < 0x00200000; }

static int32_t attach(uint32_t out, uint32_t args, int daemon)
{
    struct { int32_t version; char *name; void *group; } host = {J_VERSION, NULL, NULL};
    if (args) {
        host.name = gp(gr32(args + 4));
        host.group = java_host(gr32(args + 8));
    }
    void *env = NULL;
    int32_t r = daemon ? java_jvm(AttachCurrentThreadAsDaemon, int32_t, void **, void *)(java.host, &env, &host)
                       : java_jvm(AttachCurrentThread, int32_t, void **, void *)(java.host, &env, &host);
    java_make_executable();
    if (r != J_OK) return r;
    struct jthread *j = java_thread_for(env);
    if (out) gw32(out, j->guest);
    return r;
}

struct jthread *java_thread(void)
{
    static int told;
    void *env = NULL;
    if (!java.host || java.ended) return NULL;
    if (java_jvm(GetEnv, int32_t, void **, int32_t)(java.host, &env, J_VERSION) == J_OK) return java_thread_for(env);
    if (!__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED))
        s32_warn("a thread of the program uses Java without being attached to it; it is attached now");
    return attach(0, 0, 1) == J_OK ? java_thread_for(NULL) : NULL;
}

BRIDGE(b_destroy)
{
    java_floats_for_java(java_thread_for(NULL));
    int32_t r = java_jvm(DestroyJavaVM, int32_t)(java.host);
    java_make_executable();
    if (r == J_OK) java.ended = 1;
    java_thread_detached();
    if (java_messages) java_tell();
    R32(c, (uint32_t)r);
}

BRIDGE(b_attach) { R32(c, (uint32_t)attach(A(c, 1), A(c, 2), 0)); }
BRIDGE(b_attach_daemon) { R32(c, (uint32_t)attach(A(c, 1), A(c, 2), 1)); }

BRIDGE(b_detach)
{
    int32_t r = java_jvm(DetachCurrentThread, int32_t)(java.host);
    java_make_executable();
    if (r == J_OK) java_thread_detached();
    R32(c, (uint32_t)r);
}

BRIDGE(b_get_env)
{
    void *env = NULL;
    int32_t r = supported(A(c, 2)) || A(c, 2) == 0x00010001 ? java_jvm(GetEnv, int32_t, void **, int32_t)(java.host, &env, J_VERSION) : J_EVERSION;
    gw32(A(c, 1), r == J_OK ? java_thread_for(env)->guest : 0);
    R32(c, (uint32_t)r);
}

static uint32_t vm_for_program(void)
{
    static const struct { const char *name; bridge_fn fn; } functions[] = {
        {"JavaVM.DestroyJavaVM", b_destroy}, {"JavaVM.AttachCurrentThread", b_attach}, {"JavaVM.DetachCurrentThread", b_detach},
        {"JavaVM.GetEnv", b_get_env}, {"JavaVM.AttachCurrentThreadAsDaemon", b_attach_daemon}};
    uint32_t vm = gcalloc(1, 64), table = gcalloc(J_VM_COUNT, 4);
    for (unsigned k = 0; k < J_VM_COUNT - J_DestroyJavaVM; ++k)
        gw32(table + 4 * (J_DestroyJavaVM + k), bridge_callback(functions[k].fn, functions[k].name));
    gw32(vm, table);
    return vm;
}

static int32_t start(uint32_t vm_out, uint32_t env_out, uint32_t args)
{
    if (!args) return J_ERR;
    if (!supported(gr32(args))) return J_EVERSION;
    if (java.host) return java.ended ? J_ERR : J_EEXIST;
    static struct found found;
    if (!java.library && !find_java(&found)) {
        const char *only = getenv("S32_JAVA");
        static int told;
        if (!told++) {
            s32_warn("the program needs Java, and none for %s was found: looked in %s%s%s%s", processor, only && *only ? "S32_JAVA=" : "",
                     only && *only ? only : "JAVA_HOME, ~/Library/Java/JavaVirtualMachines, /Library/Java/JavaVirtualMachines, Homebrew and SDKMAN",
                     found.other[0] ? "; for another processor: " : "", found.other);
            s32_record_note("needed Java, and none for %s was found", processor);
        }
        return J_ERR;
    }
    if (!java.library) java.library = dlopen(found.library, RTLD_LAZY | RTLD_LOCAL);
    int32_t (*create)(jenv *, void **, void *) = java.library ? dlsym(java.library, "JNI_CreateJavaVM") : NULL;
    if (!create) {
        s32_warn("could not open the Java at %s: %s", found.library, dlerror());
        s32_record_note("needed Java, and the one at %s could not be opened", found.library);
        return J_ERR;
    }
    struct options o = {0};
    make_options(&o, gr32(args + 8), (int)gr32(args + 4), found.major);
    struct { int32_t version, count; struct option *options; uint8_t ignore; } host = {J_VERSION, o.count, o.list, 1};
    if (s32_verbose)
        for (int k = 0; k < o.count; ++k) s32_debug("java: option %s", o.list[k].text);
    s32_debug("java: starting Java %d, %s", found.major, found.library);
    jenv vm = NULL;
    void *env = NULL;
    s32_faults_before_sharing();
    int32_t r = create(&vm, &env, &host);
    s32_faults_shared(r == J_OK);
    java_make_executable();
    if (r != J_OK) {
        s32_warn("Java %d at %s did not start (%d)", found.major, found.library, r);
        s32_record_note("needed Java, and Java %d did not start (%d)", found.major, r);
        return r;
    }
    java.guest = vm_for_program();
    java.host = vm;
    java_follow_libraries();
    s32_note("Java %d runs the program's Java code: %s", found.major, found.library);
    gw32(vm_out, java.guest);
    gw32(env_out, java_thread_for(env)->guest);
    return J_OK;
}

BRIDGE(b_create)
{
    if (A(c, 0)) gw32(A(c, 0), 0);
    if (A(c, 1)) gw32(A(c, 1), 0);
    pthread_mutex_lock(&start_lock);
    int32_t r = start(A(c, 0), A(c, 1), A(c, 2));
    pthread_mutex_unlock(&start_lock);
    if (java_messages) java_tell();
    R32(c, (uint32_t)r);
}

BRIDGE(b_created)
{
    int32_t count = java.host && !java.ended;
    if (count && (int32_t)A(c, 1) > 0) gw32(A(c, 0), java.guest);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)count);
    R32(c, J_OK);
}

BRIDGE(b_default_args)
{
    int known = supported(gr32(A(c, 0)));
    if (!known) gw32(A(c, 0), 0x00010002);
    R32(c, (uint32_t)(known ? J_OK : J_EVERSION));
}

static const struct bridge_def defs[] = {
    BFN("_JNI_CreateJavaVM", b_create),
    BFN("_JNI_GetCreatedJavaVMs", b_created),
    BFN("_JNI_GetDefaultJavaVMInitArgs", b_default_args),
};

void bridge_java_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
