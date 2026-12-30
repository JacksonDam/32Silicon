// sdk: 10.6
// link: $SDK/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
/* How long references live, that long work does not pile them up, threads of the program that use Java, and the end
   through System.exit. */
#include "java/java_test.h"

#define PLACE(reference) ((unsigned)(reference) >> 8) /* in the runtime's table */

static jclass natives;
static jobject kept;

static void frames(void)
{
    jobject outside = (*env)->NewStringUTF(env, "outside");
    EQUAL((*env)->PushLocalFrame(env, 16), 0);
    jobject inside = (*env)->NewStringUTF(env, "inside"), other = (*env)->NewStringUTF(env, "other");
    CHECK((*env)->GetObjectRefType(env, inside) == JNILocalRefType);
    EQUAL((*env)->PushLocalFrame(env, 16), 0);
    (*env)->NewStringUTF(env, "deeper");
    CHECK((*env)->PopLocalFrame(env, NULL) == NULL);
    jobject result = (*env)->PopLocalFrame(env, inside);
    CHECK((*env)->GetObjectRefType(env, other) == JNIInvalidRefType);
    CHECK((*env)->GetObjectRefType(env, outside) == JNILocalRefType);
    CHECK(java_says(env, result, "inside"));
    CHECK(java_says(env, outside, "outside"));
    CHECK((*env)->GetObjectRefType(env, outside) == JNIInvalidRefType);
    EQUAL((*env)->EnsureLocalCapacity(env, 100), 0);
}

static void global(void)
{
    jobject local = (*env)->NewObject(env, natives, (*env)->GetMethodID(env, natives, "<init>", "()V"));
    jobject g = (*env)->NewGlobalRef(env, local), g2 = (*env)->NewGlobalRef(env, g);
    jweak w = (*env)->NewWeakGlobalRef(env, g);
    CHECK(g != g2 && (*env)->IsSameObject(env, g, g2) && (*env)->IsSameObject(env, w, local));
    CHECK((*env)->GetObjectRefType(env, g) == JNIGlobalRefType && (*env)->GetObjectRefType(env, w) == JNIWeakGlobalRefType);
    (*env)->DeleteLocalRef(env, local);
    (*env)->DeleteGlobalRef(env, g);
    CHECK((*env)->GetObjectRefType(env, g) == JNIInvalidRefType);
    CHECK((*env)->IsInstanceOf(env, g2, natives));
    jobject strong = (*env)->NewLocalRef(env, w);
    CHECK(strong != NULL);
    (*env)->DeleteLocalRef(env, strong);
    (*env)->DeleteGlobalRef(env, g2);
    jclass system = java_class("java/lang/System");
    jmethodID gc = (*env)->GetStaticMethodID(env, system, "gc", "()V");
    for (int k = 0; k < 50 && !(*env)->IsSameObject(env, w, NULL); ++k) (*env)->CallStaticVoidMethod(env, system, gc);
    CHECK((*env)->IsSameObject(env, w, NULL));
    (*env)->DeleteWeakGlobalRef(env, w);
    CHECK((*env)->NewGlobalRef(env, NULL) == NULL);
    (*env)->DeleteGlobalRef(env, NULL);
    (*env)->DeleteLocalRef(env, NULL);
}

static jint JNICALL add(JNIEnv *e, jclass c, jint a, jint b)
{
    jobject mine = (*e)->NewStringUTF(e, "left alone"); /* goes when this returns */
    (*e)->NewLocalRef(e, mine);
    return a + b;
}

static void many_calls(void)
{
    jclass strings = java_class("java/lang/String");
    jmethodID length = (*env)->GetMethodID(env, strings, "length", "()I"), value = (*env)->GetStaticMethodID(env, strings, "valueOf", "(I)Ljava/lang/String;");
    static const JNINativeMethod native = {"add", "(II)I", add};
    int total = 0;
    for (int k = 0; k < 200000; ++k) {
        jstring s = (*env)->CallStaticObjectMethod(env, strings, value, k);
        total += (*env)->CallIntMethod(env, s, length);
        (*env)->DeleteLocalRef(env, s);
    }
    EQUAL(total, 1088890);
    (*env)->RegisterNatives(env, natives, &native, 1);
    EQUAL((*env)->CallStaticIntMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "loop", "(I)I"), 200000), (jint)(199999LL * 100000));
    for (int k = 0; k < 200000; ++k) (*env)->DeleteGlobalRef(env, (*env)->NewGlobalRef(env, natives));
    jobject next = (*env)->NewStringUTF(env, "next");
    if (PLACE(next) > 1000) WRONG("the table has grown to %u places", PLACE(next));
    CHECK(length == (*env)->GetMethodID(env, strings, "length", "()I"));
}

static void *attached(void *daemon)
{
    JNIEnv *mine = (JNIEnv *)1;
    JavaVMAttachArgs args = {JNI_VERSION_1_4, "the program's thread", NULL};
    EQUAL((*vm)->GetEnv(vm, (void **)&mine, JNI_VERSION_1_6), JNI_EDETACHED);
    CHECK(mine == NULL);
    EQUAL(daemon ? (*vm)->AttachCurrentThreadAsDaemon(vm, (void **)&mine, NULL) : (*vm)->AttachCurrentThread(vm, (void **)&mine, &args), JNI_OK);
    CHECK(mine && mine != env);
    JNIEnv *again = NULL;
    EQUAL((*vm)->AttachCurrentThread(vm, (void **)&again, NULL), JNI_OK);
    CHECK(again == mine);
    jclass threads = (*mine)->FindClass(mine, "java/lang/Thread");
    jobject me = (*mine)->CallStaticObjectMethod(mine, threads, (*mine)->GetStaticMethodID(mine, threads, "currentThread", "()Ljava/lang/Thread;"));
    if (!daemon) CHECK(java_says(mine, (*mine)->CallObjectMethod(mine, me, (*mine)->GetMethodID(mine, threads, "getName", "()Ljava/lang/String;")), "the program's thread"));
    CHECK((*mine)->CallBooleanMethod(mine, me, (*mine)->GetMethodID(mine, threads, "isDaemon", "()Z")) == (daemon != NULL));
    CHECK((*mine)->IsInstanceOf(mine, kept, natives));
    (*mine)->ThrowNew(mine, (*mine)->FindClass(mine, "java/lang/RuntimeException"), "of this thread alone");
    CHECK((*mine)->ExceptionCheck(mine));
    (*mine)->ExceptionClear(mine);
    EQUAL((*mine)->MonitorEnter(mine, kept), 0);
    EQUAL((*mine)->MonitorExit(mine, kept), 0);
    EQUAL((*vm)->DetachCurrentThread(vm), JNI_OK);
    EQUAL((*vm)->GetEnv(vm, (void **)&again, JNI_VERSION_1_6), JNI_EDETACHED);
    EQUAL((*vm)->AttachCurrentThread(vm, (void **)&again, NULL), JNI_OK);
    CHECK((*again)->FindClass(again, "java/lang/String") != NULL);
    EQUAL((*vm)->DetachCurrentThread(vm), JNI_OK);
    return NULL;
}

static void threads(void)
{
    kept = (*env)->NewGlobalRef(env, (*env)->NewObject(env, natives, (*env)->GetMethodID(env, natives, "<init>", "()V")));
    for (int round = 0; round < 4; ++round) {
        pthread_t list[8];
        for (int k = 0; k < 8; ++k) pthread_create(&list[k], NULL, attached, k % 2 ? (void *)1 : NULL);
        for (int k = 0; k < 8; ++k) pthread_join(list[k], NULL);
    }
    CHECK(!(*env)->ExceptionCheck(env));
}

static void last(void) { java_done("java_references"); }

int main(void)
{
    java_start("java_references");
    natives = (*env)->NewGlobalRef(env, java_class("t/Natives"));
    frames();
    global();
    many_calls();
    threads();
    NO_EXCEPTION();
    JavaVM *same = NULL;
    EQUAL((*env)->GetJavaVM(env, &same), 0);
    CHECK(same == vm);
    /* System.exit ends the program, with what it wants done at the end */
    atexit(last);
    jclass system = java_class("java/lang/System");
    (*env)->CallStaticVoidMethod(env, system, (*env)->GetStaticMethodID(env, system, "exit", "(I)V"), 0);
    printf("still there after System.exit\n");
    return 1;
}
