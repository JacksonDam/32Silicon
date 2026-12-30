// sdk: 10.6
// link: $SDK/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
/* Strings, arrays of every type with each way of giving them back, and direct buffers. */
#include "java/java_test.h"

static const jchar wide[] = {'G', 'r', 0xfc, 0xdf, 'e', ' ', 0x65e5, 0xd834, 0xdd1e, 0, 'x'};
/* Java's form of UTF-8: a surrogate is three bytes and zero is two */
static const char narrow[] = "Gr\xc3\xbc\xc3\x9f" "e \xe6\x97\xa5\xed\xa0\xb4\xed\xb4\x9e\xc0\x80x";

static void strings(void)
{
    jstring s = (*env)->NewString(env, wide, 11);
    EQUAL((*env)->GetStringLength(env, s), 11);
    EQUAL((*env)->GetStringUTFLength(env, s), sizeof(narrow) - 1);
    jboolean copy = 9;
    const jchar *c = (*env)->GetStringChars(env, s, &copy);
    CHECK(c && !memcmp(c, wide, sizeof(wide)));
    CHECK(copy == JNI_TRUE || copy == JNI_FALSE);
    (*env)->ReleaseStringChars(env, s, c);
    c = (*env)->GetStringCritical(env, s, NULL);
    CHECK(c && !memcmp(c, wide, sizeof(wide)));
    (*env)->ReleaseStringCritical(env, s, c);
    const char *u = (*env)->GetStringUTFChars(env, s, &copy);
    CHECK(u && !strcmp(u, narrow));
    (*env)->ReleaseStringUTFChars(env, s, u);
    jstring same = (*env)->NewStringUTF(env, narrow);
    CHECK((*env)->CallBooleanMethod(env, s, (*env)->GetMethodID(env, java_class("java/lang/String"), "equals", "(Ljava/lang/Object;)Z"), same));
    jchar part[4] = {1, 1, 1, 0x7777};
    (*env)->GetStringRegion(env, s, 6, 3, part);
    CHECK(part[0] == 0x65e5 && part[1] == 0xd834 && part[2] == 0xdd1e && part[3] == 0x7777);
    char bytes[16];
    memset(bytes, 'z', sizeof(bytes));
    (*env)->GetStringUTFRegion(env, s, 2, 2, bytes);
    CHECK(!memcmp(bytes, "\xc3\xbc\xc3\x9f", 4));
    (*env)->GetStringRegion(env, s, 9, 3, part);
    jthrowable e = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    CHECK((*env)->IsInstanceOf(env, e, java_class("java/lang/StringIndexOutOfBoundsException")));
    jstring empty = (*env)->NewStringUTF(env, "");
    EQUAL((*env)->GetStringLength(env, empty), 0);
    u = (*env)->GetStringUTFChars(env, empty, NULL);
    CHECK(u && !*u);
    (*env)->ReleaseStringUTFChars(env, empty, u);
    CHECK((*env)->NewStringUTF(env, NULL) == NULL);
}

#define EACH_TYPE(X) \
    X(Boolean, jboolean, 1, 0) X(Byte, jbyte, -100, 101) X(Char, jchar, 0xfffe, 3) X(Short, jshort, -30000, 77) X(Int, jint, -2000000000, 5) \
    X(Long, jlong, -5000000000LL, 1LL << 60) X(Float, jfloat, 1.25f, -3e30f) X(Double, jdouble, 1e300, -0.5)

#define ARRAY_TEST(Name, type, first, second) \
static void array_##Name(void) \
{ \
    enum { COUNT = 100 }; \
    type values[COUNT], back[COUNT]; \
    jboolean copy = 9; \
    type##Array a = (*env)->New##Name##Array(env, COUNT); \
    EQUAL((*env)->GetArrayLength(env, a), COUNT); \
    for (int k = 0; k < COUNT; ++k) values[k] = k % 3 ? (type)first : (type)second; \
    (*env)->Set##Name##ArrayRegion(env, a, 0, COUNT, values); \
    type *e = (*env)->Get##Name##ArrayElements(env, a, &copy); \
    CHECK(e && !memcmp(e, values, sizeof(values))); \
    CHECK(copy == JNI_TRUE || copy == JNI_FALSE); \
    e[1] = (type)second; /* given back and kept */ \
    (*env)->Release##Name##ArrayElements(env, a, e, JNI_COMMIT); \
    (*env)->Get##Name##ArrayRegion(env, a, 1, 1, back); \
    CHECK(back[0] == (type)second); \
    e[2] = (type)second; \
    (*env)->Release##Name##ArrayElements(env, a, e, 0); \
    (*env)->Get##Name##ArrayRegion(env, a, 2, 1, back); \
    CHECK(back[0] == (type)second); \
    e = (*env)->Get##Name##ArrayElements(env, a, &copy); \
    e[0] = (type)first; /* thrown away if it was a copy */ \
    (*env)->Release##Name##ArrayElements(env, a, e, JNI_ABORT); \
    (*env)->Get##Name##ArrayRegion(env, a, 0, 1, back); \
    CHECK(back[0] == (copy ? (type)second : (type)first)); \
    e = (*env)->GetPrimitiveArrayCritical(env, a, NULL); \
    CHECK(e && e[2] == (type)second && e[4] == (type)first); \
    e[4] = (type)second; \
    (*env)->ReleasePrimitiveArrayCritical(env, a, e, 0); \
    (*env)->Get##Name##ArrayRegion(env, a, 3, 2, back); \
    CHECK(back[0] == values[3] && back[1] == (type)second); \
    (*env)->Get##Name##ArrayRegion(env, a, COUNT - 1, 2, back); \
    jthrowable out = (*env)->ExceptionOccurred(env); \
    (*env)->ExceptionClear(env); \
    CHECK((*env)->IsInstanceOf(env, out, java_class("java/lang/ArrayIndexOutOfBoundsException"))); \
    a = (*env)->New##Name##Array(env, 0); \
    e = (*env)->Get##Name##ArrayElements(env, a, NULL); \
    CHECK(e != NULL); \
    (*env)->Release##Name##ArrayElements(env, a, e, 0); \
    NO_EXCEPTION(); \
}
EACH_TYPE(ARRAY_TEST)

/* giving elements back is allowed while an exception waits, which has to wait on */
static void give_back_with_exception(void)
{
    jintArray a = (*env)->NewIntArray(env, 3);
    jint *e = (*env)->GetIntArrayElements(env, a, NULL), v = 0;
    e[1] = 99;
    (*env)->ThrowNew(env, java_class("java/lang/RuntimeException"), "waits");
    (*env)->ReleaseIntArrayElements(env, a, e, 0);
    CHECK((*env)->ExceptionCheck(env));
    (*env)->ExceptionClear(env);
    (*env)->GetIntArrayRegion(env, a, 1, 1, &v);
    EQUAL(v, 99);
}

static void objects(void)
{
    jclass strings_ = java_class("java/lang/String");
    jstring first = (*env)->NewStringUTF(env, "first");
    jobjectArray a = (*env)->NewObjectArray(env, 3, strings_, first);
    EQUAL((*env)->GetArrayLength(env, a), 3);
    (*env)->SetObjectArrayElement(env, a, 1, (*env)->NewStringUTF(env, "second"));
    (*env)->SetObjectArrayElement(env, a, 2, NULL);
    CHECK(java_says(env, (*env)->GetObjectArrayElement(env, a, 0), "first"));
    CHECK(java_says(env, (*env)->GetObjectArrayElement(env, a, 1), "second"));
    CHECK((*env)->GetObjectArrayElement(env, a, 2) == NULL);
    (*env)->SetObjectArrayElement(env, a, 0, strings_);
    jthrowable e = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    CHECK((*env)->IsInstanceOf(env, e, java_class("java/lang/ArrayStoreException")));
}

static void buffers(void)
{
    enum { SIZE = 100000 };
    jclass natives = java_class("t/Natives"), kind = java_class("java/nio/ByteBuffer");
    jmethodID sum = (*env)->GetStaticMethodID(env, natives, "sum", "(Ljava/nio/ByteBuffer;)I");
    jmethodID fill = (*env)->GetStaticMethodID(env, natives, "fill", "(Ljava/nio/ByteBuffer;I)V");
    unsigned char *memory = malloc(SIZE);
    memset(memory, 1, SIZE);
    jobject ours = (*env)->NewDirectByteBuffer(env, memory, SIZE);
    CHECK(ours && (*env)->IsInstanceOf(env, ours, kind));
    CHECK((*env)->GetDirectBufferAddress(env, ours) == memory);
    EQUAL((*env)->GetDirectBufferCapacity(env, ours), SIZE);
    EQUAL((*env)->CallStaticIntMethod(env, natives, sum, ours), SIZE);
    memory[5] = 101;
    EQUAL((*env)->CallStaticIntMethod(env, natives, sum, ours), SIZE + 100);
    (*env)->CallStaticVoidMethod(env, natives, fill, ours, 3);
    CHECK(memory[0] == 3 && memory[SIZE - 1] == 3);

    jobject javas = (*env)->CallStaticObjectMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "direct", "(I)Ljava/nio/ByteBuffer;"), SIZE);
    unsigned char *at = (*env)->GetDirectBufferAddress(env, javas);
    CHECK(at != NULL);
    int right = 1;
    for (int k = 0; at && k < SIZE; ++k) right &= at[k] == (k & 255);
    CHECK(right);
    CHECK((*env)->GetDirectBufferAddress(env, javas) == at);
    jint before = (*env)->CallStaticIntMethod(env, natives, sum, javas);
    if (at) at[0] = 200;
    EQUAL((*env)->CallStaticIntMethod(env, natives, sum, javas), before + 200);
    (*env)->CallStaticVoidMethod(env, natives, fill, javas, 9);
    CHECK(at && at[0] == 9 && at[SIZE - 1] == 9);
    /* one of ints over the same memory: its capacity counts ints */
    jobject ints = (*env)->CallObjectMethod(env, javas, (*env)->GetMethodID(env, kind, "asIntBuffer", "()Ljava/nio/IntBuffer;"));
    EQUAL((*env)->GetDirectBufferCapacity(env, ints), SIZE / 4);
    int *words = (*env)->GetDirectBufferAddress(env, ints);
    CHECK(words && words[SIZE / 4 - 1] == 0x09090909);
    jobject heap = (*env)->CallStaticObjectMethod(env, kind, (*env)->GetStaticMethodID(env, kind, "allocate", "(I)Ljava/nio/ByteBuffer;"), 10);
    CHECK(!(*env)->GetDirectBufferAddress(env, heap));
    CHECK((*env)->GetDirectBufferCapacity(env, heap) == -1);
    NO_EXCEPTION();
}

int main(void)
{
    java_start("java_data");
    strings();
#define RUN(Name, type, first, second) array_##Name();
    EACH_TYPE(RUN)
    give_back_with_exception();
    objects();
    buffers();
    NO_EXCEPTION();
    java_done("java_data");
    return 0;
}
