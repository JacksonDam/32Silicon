/* What the java_ tests share: they print the lines that went wrong and then "NAME: done". On a Mac without a Java for the
   runtime's processor, JAVA_TEST_CPU, they check that it is refused properly and that there is really none. */
#include <JavaVM/jni.h>
#include <dirent.h>
#include <libkern/OSByteOrder.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "classes.h"

#define CPU_ARM64 0x0100000c
#define CPU_X86_64 0x01000007

static JavaVM *vm;
static JNIEnv *env;
static char class_folder[1024];

#define WRONG(...) (printf("line %d: ", __LINE__), printf(__VA_ARGS__), printf("\n"))
#define CHECK(x) ((x) ? (void)0 : (void)WRONG("%s", #x))
#define EQUAL(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); if (a_ != b_) WRONG("%s is %lld, not %lld", #a, a_, b_); } while (0)
#define REAL(a, b) do { double a_ = (a), b_ = (b); if (a_ != b_) WRONG("%s is %.17g, not %.17g", #a, a_, b_); } while (0)
#define NO_EXCEPTION() do { if ((*env)->ExceptionCheck(env)) { WRONG("an exception"); (*env)->ExceptionDescribe(env); (*env)->ExceptionClear(env); } } while (0)

static int java_runs_on(const char *path, unsigned cpu)
{
    unsigned words[64] = {0};
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fread(words, 4, 64, f);
    fclose(f);
    if (words[0] == MH_MAGIC_64) return words[1] == cpu;
    if (words[0] != FAT_CIGAM) return 0;
    for (unsigned k = 0; k < OSSwapInt32(words[1]) && k < 8; ++k)
        if (OSSwapInt32(words[2 + 5 * k]) == cpu) return 1;
    return 0;
}

static const char *java_somewhere(unsigned cpu)
{
    static const char *const folders[] = {"/Library/Java/JavaVirtualMachines", "/opt/homebrew/opt", "/usr/local/opt"};
    static const char *const homes[] = {"Contents/Home", "libexec/openjdk.jdk/Contents/Home"};
    static char path[1024];
    for (int k = 0; k < 3; ++k) {
        DIR *d = opendir(folders[k]);
        for (struct dirent *e; d && (e = readdir(d));) {
            if (k && strncmp(e->d_name, "openjdk", 7)) continue;
            for (int h = 0; h < 4; ++h) {
                snprintf(path, sizeof(path), "%s/%s/%s/%slib/server/libjvm.dylib", folders[k], e->d_name, homes[h / 2], h % 2 ? "jre/" : "");
                if (java_runs_on(path, cpu)) return path;
            }
        }
        if (d) closedir(d);
    }
    return NULL;
}

/* the folder with the classes that all tests share */
static void java_write_classes(void)
{
    char path[1200];
    snprintf(class_folder, sizeof(class_folder), "%s/classes", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    mkdir(class_folder, 0700);
    snprintf(path, sizeof(path), "%s/t", class_folder);
    mkdir(path, 0700);
    for (unsigned k = 0; k < sizeof(classes) / sizeof(classes[0]); ++k) {
        snprintf(path, sizeof(path), "%s/%s", class_folder, classes[k].path);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(classes[k].bytes, 1, classes[k].size, f) != classes[k].size) {
            printf("cannot write %s\n", path);
            exit(1);
        }
        fclose(f);
    }
}

static void java_done(const char *name)
{
    printf("%s: done\n", name);
    fflush(stdout);
}

/* The options after count are strings for JavaVMOption. */
static void java_start_with(const char *name, int count, ...)
{
    char class_path[1100];
    JavaVMOption options[16];
    JavaVMInitArgs args = {JNI_VERSION_1_6, count + 1, options, JNI_FALSE};
    va_list va;
    java_write_classes();
    snprintf(class_path, sizeof(class_path), "-Djava.class.path=%s", class_folder);
    memset(options, 0, sizeof(options));
    options[0].optionString = class_path;
    va_start(va, count);
    for (int k = 1; k <= count; ++k) options[k].optionString = va_arg(va, char *);
    va_end(va);
    vm = (JavaVM *)1;
    env = (JNIEnv *)1;
    jint r = JNI_CreateJavaVM(&vm, (void **)&env, &args);
    if (r == JNI_OK) return;
    const char *cpu = getenv("JAVA_TEST_CPU"), *there = java_somewhere(cpu && !strcmp(cpu, "x86_64") ? CPU_X86_64 : CPU_ARM64);
    EQUAL(r, JNI_ERR);
    CHECK(!vm);
    CHECK(!env);
    if (there) printf("no Java, but there is %s\n", there);
    fprintf(stderr, "%s: no Java for this processor, nothing else was tested\n", name);
    java_done(name);
    exit(0);
}

#define java_start(name) java_start_with(name, 0)

static inline jclass java_class(const char *name)
{
    jclass c = (*env)->FindClass(env, name);
    if (!c) {
        printf("no class %s\n", name);
        (*env)->ExceptionDescribe(env);
        exit(1);
    }
    return c;
}

/* compares and drops the reference */
static inline int java_says(JNIEnv *e, jstring s, const char *text)
{
    if (!s) return text == NULL;
    const char *t = (*e)->GetStringUTFChars(e, s, NULL);
    int same = t && text && !strcmp(t, text);
    if (!same) printf("'%s' instead of '%s'\n", t ? t : "(null)", text ? text : "(null)");
    if (t) (*e)->ReleaseStringUTFChars(e, s, t);
    (*e)->DeleteLocalRef(e, s);
    return same;
}

static inline jstring java_static_string(jclass c, const char *name)
{
    return (*env)->CallStaticObjectMethod(env, c, (*env)->GetStaticMethodID(env, c, name, "()Ljava/lang/String;"));
}
