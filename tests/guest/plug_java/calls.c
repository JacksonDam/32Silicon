// sdk: 10.6
/* A library that Java code loads: its functions are found by their names. */
#include <JavaVM/jni.h>
#include <stdio.h>
#include <stdlib.h>

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved)
{
    JNIEnv *env = NULL;
    setenv("JAVA_LIBRARY_LOADED", "1", 1);
    return (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_4) == JNI_OK && (*env)->FindClass(env, "java/lang/String") ? JNI_VERSION_1_4 : JNI_ERR;
}

JNIEXPORT jint JNICALL Java_t_Library_twice(JNIEnv *env, jclass c, jint x) { return 2 * x; }

JNIEXPORT jstring JNICALL Java_t_Library_over__I(JNIEnv *env, jclass c, jint x)
{
    char text[32];
    snprintf(text, sizeof(text), "int %d", (int)x);
    return (*env)->NewStringUTF(env, text);
}

JNIEXPORT jstring JNICALL Java_t_Library_over__Ljava_lang_String_2(JNIEnv *env, jclass c, jstring x)
{
    char text[32];
    const char *s = (*env)->GetStringUTFChars(env, x, NULL);
    snprintf(text, sizeof(text), "String %s", s);
    (*env)->ReleaseStringUTFChars(env, x, s);
    return (*env)->NewStringUTF(env, text);
}

JNIEXPORT jdouble JNICALL Java_t_Library_under_1score(JNIEnv *env, jobject self, jdouble x, jlong j) { return x + (jdouble)j - 0.25; }
