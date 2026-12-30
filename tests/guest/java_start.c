// sdk: 10.6
// link: $SDK/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
/* Starting a VM the way programs of 2005 to 2012 did, with options that later ones do not know, and ending it. */
#include "java/java_test.h"
#include <dlfcn.h>

static int lines;
static char output[1 << 20];

static jint JNICALL print(FILE *f, const char *format, va_list va)
{
    size_t used = strlen(output);
    ++lines;
    return vsnprintf(output + used, sizeof(output) - used, format, va);
}

static void JNICALL ended(jint code) {}

static void versions(void)
{
    static const jint good[] = {JNI_VERSION_1_2, JNI_VERSION_1_4, 0x00010005, JNI_VERSION_1_6};
    for (int k = 0; k < 4; ++k) {
        JavaVMInitArgs args = {good[k], 0, NULL, JNI_FALSE};
        EQUAL(JNI_GetDefaultJavaVMInitArgs(&args), JNI_OK);
        CHECK(args.version == good[k]);
    }
    JavaVMInitArgs args = {0x00770000, 0, NULL, JNI_FALSE};
    EQUAL(JNI_GetDefaultJavaVMInitArgs(&args), JNI_EVERSION);
    vm = (JavaVM *)1;
    args.version = 0x00770000;
    EQUAL(JNI_CreateJavaVM(&vm, (void **)&env, &args), JNI_EVERSION);
    CHECK(vm == NULL);
    jsize count = 7;
    EQUAL(JNI_GetCreatedJavaVMs(&vm, 1, &count), JNI_OK);
    EQUAL(count, 0);
}

static int property_is(const char *name, const char *value)
{
    jclass system = java_class("java/lang/System");
    jmethodID get = (*env)->GetStaticMethodID(env, system, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;");
    return java_says(env, (*env)->CallStaticObjectMethod(env, system, get, (*env)->NewStringUTF(env, name)), value);
}

int main(void)
{
    char folder[1100], extensions[1200];
    versions();
    java_write_classes();
    snprintf(extensions, sizeof(extensions), "-Djava.ext.dirs=%s", class_folder);
    snprintf(folder, sizeof(folder), "-Djava.class.path=%s", class_folder);
    JavaVMOption options[] = {
        {folder}, {"-Xmx64m"}, {"-Xms8m"}, {"-Xss256k"}, {"-client"}, {"-Xincgc"}, {"-XX:MaxPermSize=128m"}, {"-XX:PermSize=16m"},
        {"-XX:+UseConcMarkSweepGC"}, {"-XX:+CMSClassUnloadingEnabled"}, {"-Djava.awt.headless=true"}, {"-Xbootclasspath/p:/nowhere/patch.jar"},
        {"-Djava.endorsed.dirs=/nowhere"}, {extensions}, {"-Dtheir.property=a value"}, {"-Djava.security.manager"}, {"-XX:+NoSuchOptionAtAll"},
        {"-Xdock:name=Program"}, {"-Djava.home=/System/Library/Frameworks/JavaVM.framework/Home"}, {"-XX:+PrintFlagsFinal"},
        {"vfprintf", print}, {"exit", ended}};
    JavaVMInitArgs args = {JNI_VERSION_1_4, sizeof(options) / sizeof(options[0]), options, JNI_FALSE};
    /* as programs do that must also run without the framework */
    void *library = dlopen("/System/Library/Frameworks/JavaVM.framework/JavaVM", RTLD_LAZY);
    CHECK(library != NULL);
    jint (JNICALL *create)(JavaVM **, void **, void *) = library ? dlsym(library, "JNI_CreateJavaVM") : NULL;
    CHECK(create == JNI_CreateJavaVM);
    if (create(&vm, (void **)&env, &args) != JNI_OK) java_start("java_start"); /* ends here without a Java, and says when there is one */
    if (!env) return 1;
    CHECK(lines > 0 && strstr(output, "MaxHeapSize"));
    EQUAL((*env)->GetVersion(env), JNI_VERSION_1_6);
    CHECK(property_is("their.property", "a value"));
    CHECK(property_is("java.awt.headless", "true"));
    CHECK(java_class("t/Values") != NULL);
    JavaVM *second = NULL, *list[2] = {NULL, NULL};
    JNIEnv *second_env = NULL;
    EQUAL(create(&second, (void **)&second_env, &args), JNI_EEXIST);
    jsize count = 0;
    EQUAL(JNI_GetCreatedJavaVMs(list, 2, &count), JNI_OK);
    EQUAL(count, 1);
    CHECK(list[0] == vm);
    EQUAL((*vm)->GetEnv(vm, (void **)&second_env, JNI_VERSION_1_2), JNI_OK);
    CHECK(second_env == env);
    EQUAL((*vm)->GetEnv(vm, (void **)&second_env, 0x30010000), JNI_EVERSION);
    EQUAL((*vm)->DestroyJavaVM(vm), JNI_OK);
    EQUAL(JNI_GetCreatedJavaVMs(list, 2, &count), JNI_OK);
    EQUAL(count, 0);
    java_done("java_start");
    return 0;
}
