// sdk: 10.6
// link: $SDK/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
/* Functions of the program as native methods: every type, many arguments, exceptions both ways, calls in calls, Java's
   threads, and a library that Java code loads. */
#include "java/java_test.h"
#include <fenv.h>

static jclass natives;
static pthread_t main_thread;
static int on_other_threads, bad_threads;

#define PARAMETERS JNIEnv *e, jobject self, jboolean z, jbyte b, jchar c, jshort s, jint i, jlong j, jfloat f, jdouble d, jobject l
static void look(PARAMETERS)
{
    CHECK(e == env);
    CHECK((*e)->IsInstanceOf(e, self, natives));
    EQUAL((*e)->GetIntField(e, self, (*e)->GetFieldID(e, natives, "mark", "I")), 7);
    CHECK(z == JNI_TRUE && b == -3 && c == 0x20ac && s == -300 && i == 70000 && j == -5000000000LL && f == 1.5f && d == -2.25);
    CHECK(java_says(e, (*e)->NewLocalRef(e, l), "object"));
}
#define GIVE(letter, type, value) \
    static type JNICALL give##letter(PARAMETERS) \
    { \
        look(e, self, z, b, c, s, i, j, f, d, l); \
        return value; \
    }
GIVE(Z, jboolean, !z)
GIVE(B, jbyte, b * 2)
GIVE(C, jchar, c + 1)
GIVE(S, jshort, s * 2)
GIVE(I, jint, -i)
GIVE(J, jlong, j * 3)
GIVE(F, jfloat, f / 4)
GIVE(D, jdouble, d / 8)
GIVE(L, jobject, (*e)->GetObjectClass(e, l))

static jlong JNICALL many(JNIEnv *e, jclass c, jbyte a1, jshort a2, jboolean a3, jchar a4, jint a5, jlong a6, jbyte a7, jfloat f1, jdouble d1, jint a8,
                          jbyte a9, jbyte a10, jshort a11, jint a12, jlong a13, jfloat f2, jfloat f3, jdouble d2, jfloat f4, jdouble d3, jfloat f5,
                          jfloat f6, jdouble d4, jfloat f7, jboolean a14, jlong a15, jbyte a16, jobject a17, jchar a18, jintArray a19, jstring a20)
{
    CHECK((*e)->IsSameObject(e, c, natives));
    CHECK(a1 == -1 && a2 == 2 && a3 == 1 && a4 == 'd' && a5 == 5 && a6 == 6 && a7 == 7 && a8 == 8 && a9 == 9 && a10 == -10 && a11 == 11 && a12 == 12);
    CHECK(a13 == 13 && a14 == 1 && a15 == 15 && a16 == 16 && a18 == 'r');
    CHECK(f1 == 1.5f && d1 == 2.5 && f2 == 3.5f && f3 == 4.5f && d2 == 5.5 && f4 == 6.5f && d3 == 7.5 && f5 == 8.5f && f6 == 9.5f && d4 == 10.5 && f7 == 11.5f);
    CHECK(java_says(e, a17, "x"));
    EQUAL((*e)->GetArrayLength(e, a19), 2);
    CHECK(java_says(e, a20, "twenty"));
    return 0x123456789abcdefLL;
}

static jint JNICALL add(JNIEnv *e, jclass c, jint a, jint b)
{
    if (!pthread_equal(pthread_self(), main_thread)) {
        JNIEnv *mine = NULL;
        if (e == env || (*vm)->GetEnv(vm, (void **)&mine, JNI_VERSION_1_4) != JNI_OK || mine != e) __sync_fetch_and_add(&bad_threads, 1);
        __sync_fetch_and_add(&on_other_threads, 1);
    }
    return a + b;
}

static void JNICALL fail(JNIEnv *e, jclass c, jstring message)
{
    const char *text = (*e)->GetStringUTFChars(e, message, NULL);
    (*e)->ThrowNew(e, (*e)->FindClass(e, "java/lang/IllegalStateException"), text);
    (*e)->ReleaseStringUTFChars(e, message, text);
    CHECK((*e)->ExceptionCheck(e));
}

static jint JNICALL again(JNIEnv *e, jclass c, jint depth)
{
    return (*e)->CallStaticIntMethod(e, c, (*e)->GetStaticMethodID(e, c, "recurse", "(I)I"), depth) + 1;
}

static void JNICALL rounding(JNIEnv *e, jclass c)
{
    fesetround(FE_UPWARD);
}

static void register_all(void)
{
#define ALL "(ZBCSIJFDLjava/lang/Object;)"
    static const JNINativeMethod list[] = {
        {"giveZ", ALL "Z", giveZ}, {"giveB", ALL "B", giveB}, {"giveC", ALL "C", giveC}, {"giveS", ALL "S", giveS}, {"giveI", ALL "I", giveI},
        {"giveJ", ALL "J", giveJ}, {"giveF", ALL "F", giveF}, {"giveD", ALL "D", giveD}, {"giveL", ALL "Ljava/lang/Object;", giveL},
        {"many", "(BSZCIJBFDIBBSIJFFDFDFFDFZJBLjava/lang/Object;C[ILjava/lang/String;)J", many},
        {"add", "(II)I", add}, {"fail", "(Ljava/lang/String;)V", fail}, {"again", "(I)I", again}, {"rounding", "()V", rounding}};
    EQUAL((*env)->RegisterNatives(env, natives, list, sizeof(list) / sizeof(list[0])), 0);
    static const JNINativeMethod wrong = {"nothing", "()V", rounding};
    CHECK((*env)->RegisterNatives(env, natives, &wrong, 1) < 0);
    jthrowable t = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    CHECK((*env)->IsInstanceOf(env, t, java_class("java/lang/NoSuchMethodError")));
}

static void library(void)
{
    char path[1024];
    jclass c = java_class("t/Library");
    if (!realpath("plug_java/calls.dylib", path)) {
        printf("no plug_java/calls.dylib\n");
        return;
    }
    jstring r = (*env)->CallStaticObjectMethod(env, c, (*env)->GetStaticMethodID(env, c, "use", "(Ljava/lang/String;)Ljava/lang/String;"),
                                               (*env)->NewStringUTF(env, path));
    NO_EXCEPTION();
    CHECK(java_says(env, r, "42 int 5 String five 1.099511627777E12 missing"));
    CHECK(getenv("JAVA_LIBRARY_LOADED") != NULL);
}

int main(void)
{
    main_thread = pthread_self();
    java_start("java_natives");
    natives = (*env)->NewGlobalRef(env, java_class("t/Natives"));
    register_all();
    CHECK(java_says(env, java_static_string(natives, "all"), "false -6 8365 -600 -70000 -15000000000 0.375 -0.28125 class java.lang.String"));
    NO_EXCEPTION();
    EQUAL((*env)->CallStaticLongMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "allMany", "()J")), 0x123456789abcdefLL);
    NO_EXCEPTION();
    jmethodID loop = (*env)->GetStaticMethodID(env, natives, "loop", "(I)I");
    EQUAL((*env)->CallStaticIntMethod(env, natives, loop, 200000), (jint)(199999LL * 100000));
    CHECK(java_says(env, (*env)->CallStaticObjectMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "caught", "(Ljava/lang/String;)Ljava/lang/String;"),
                                                        (*env)->NewStringUTF(env, "a message")), "caught a message"));
    NO_EXCEPTION();
    EQUAL((*env)->CallStaticIntMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "recurse", "(I)I"), 30), 60);
    EQUAL((*env)->CallStaticIntMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "threads", "(II)I"), 4, 1000), 4 * 499500);
    NO_EXCEPTION();
    EQUAL(on_other_threads, 4000);
    EQUAL(bad_threads, 0);
    /* Java calculates as always, whatever the program has set, and the program finds its setting again */
    double usual = 0, java;
    for (int k = 1; k <= 1000; ++k) usual += 1.0 / (3 * k);
    java = (*env)->CallStaticDoubleMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "third", "()D"));
    EQUAL(fegetround(), FE_UPWARD);
    fesetround(FE_TONEAREST);
    REAL(java, usual);
    EQUAL((*env)->UnregisterNatives(env, natives), 0);
    (*env)->CallStaticIntMethod(env, natives, loop, 1);
    jthrowable t = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    CHECK((*env)->IsInstanceOf(env, t, java_class("java/lang/UnsatisfiedLinkError")));
    library();
    java_done("java_natives");
    return 0;
}
