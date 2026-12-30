#ifndef S32_JAVA_H
#define S32_JAVA_H

#include "bridge.h"

/* The Java Native Interface (JNI 1.6), carried out by the 64-bit Java on this Mac. java_vm.c finds and starts it and has
   the invocation interface, java.c the program's function table, java_natives.c the program's functions that Java calls. */

typedef void ***jenv; /* what a JNIEnv * or JavaVM * of the host points to: its table */

enum { J_OK = 0, J_ERR = -1, J_EDETACHED = -2, J_EVERSION = -3, J_EEXIST = -5, J_EINVAL = -6, J_VERSION = 0x00010006 };

#define J_EACH_TYPE(X, before, after) \
    X(before##Boolean##after) X(before##Byte##after) X(before##Char##after) X(before##Short##after) X(before##Int##after) \
    X(before##Long##after) X(before##Float##after) X(before##Double##after)
#define J_THREE(X, name) X(name) X(name##V) X(name##A)
#define J_CALLS(X, before) \
    J_THREE(X, before##ObjectMethod) J_THREE(X, before##BooleanMethod) J_THREE(X, before##ByteMethod) J_THREE(X, before##CharMethod) \
    J_THREE(X, before##ShortMethod) J_THREE(X, before##IntMethod) J_THREE(X, before##LongMethod) J_THREE(X, before##FloatMethod) \
    J_THREE(X, before##DoubleMethod) J_THREE(X, before##VoidMethod)

/* the functions in the order of the table, which starts with four empty places */
#define J_FUNCTIONS(X) \
    X(GetVersion) X(DefineClass) X(FindClass) X(FromReflectedMethod) X(FromReflectedField) X(ToReflectedMethod) X(GetSuperclass) \
    X(IsAssignableFrom) X(ToReflectedField) X(Throw) X(ThrowNew) X(ExceptionOccurred) X(ExceptionDescribe) X(ExceptionClear) \
    X(FatalError) X(PushLocalFrame) X(PopLocalFrame) X(NewGlobalRef) X(DeleteGlobalRef) X(DeleteLocalRef) X(IsSameObject) \
    X(NewLocalRef) X(EnsureLocalCapacity) X(AllocObject) J_THREE(X, NewObject) X(GetObjectClass) X(IsInstanceOf) X(GetMethodID) \
    J_CALLS(X, Call) J_CALLS(X, CallNonvirtual) \
    X(GetFieldID) X(GetObjectField) J_EACH_TYPE(X, Get, Field) X(SetObjectField) J_EACH_TYPE(X, Set, Field) \
    X(GetStaticMethodID) J_CALLS(X, CallStatic) \
    X(GetStaticFieldID) X(GetStaticObjectField) J_EACH_TYPE(X, GetStatic, Field) X(SetStaticObjectField) J_EACH_TYPE(X, SetStatic, Field) \
    X(NewString) X(GetStringLength) X(GetStringChars) X(ReleaseStringChars) X(NewStringUTF) X(GetStringUTFLength) X(GetStringUTFChars) \
    X(ReleaseStringUTFChars) X(GetArrayLength) X(NewObjectArray) X(GetObjectArrayElement) X(SetObjectArrayElement) \
    J_EACH_TYPE(X, New, Array) J_EACH_TYPE(X, Get, ArrayElements) J_EACH_TYPE(X, Release, ArrayElements) \
    J_EACH_TYPE(X, Get, ArrayRegion) J_EACH_TYPE(X, Set, ArrayRegion) \
    X(RegisterNatives) X(UnregisterNatives) X(MonitorEnter) X(MonitorExit) X(GetJavaVM) X(GetStringRegion) X(GetStringUTFRegion) \
    X(GetPrimitiveArrayCritical) X(ReleasePrimitiveArrayCritical) X(GetStringCritical) X(ReleaseStringCritical) \
    X(NewWeakGlobalRef) X(DeleteWeakGlobalRef) X(ExceptionCheck) X(NewDirectByteBuffer) X(GetDirectBufferAddress) \
    X(GetDirectBufferCapacity) X(GetObjectRefType)

#define J_ENUM(name) J_##name,
enum { J_RESERVED = 3, J_FUNCTIONS(J_ENUM) J_COUNT };
_Static_assert(J_CallNonvirtualVoidMethodA == 93 && J_CallStaticVoidMethodA == 143 && J_GetObjectRefType == 232, "the order of the table");

/* and of the JavaVM's table, which starts with three */
enum { J_DestroyJavaVM = 3, J_AttachCurrentThread, J_DetachCurrentThread, J_GetEnv, J_AttachCurrentThreadAsDaemon, J_VM_COUNT };

/* java_jni(env, FindClass, void *, const char *)(env, name) */
#define java_jni(env, name, result, ...) ((result (*)(jenv, ##__VA_ARGS__))(*(env))[J_##name])

union jvalue {
    uint8_t z;
    int8_t b;
    uint16_t c;
    int16_t s;
    int32_t i;
    int64_t j;
    float f;
    double d;
    void *l;
};

enum { JAVA_LOCAL = 1, JAVA_GLOBAL, JAVA_WEAK };

#if defined(__x86_64__)
struct java_floats { uint32_t mxcsr; uint16_t control; };
#endif

struct jthread {
    jenv env;       /* NULL while the thread is detached */
    uint32_t guest; /* its JNIEnv * */
    uint32_t frame; /* of local references, the innermost */
#if defined(__x86_64__)
    struct java_floats floats; /* the program's, while Java runs */
#endif
};

/* a method or field: types has one letter for each argument, L for every kind of reference */
struct java_id {
    void *host;
    struct java_id *next;
    uint32_t guest;
    uint8_t field;
    unsigned count;
    char types[];
};

struct jthread *java_thread(void);            /* attaches it if need be; NULL without a running Java */
struct jthread *java_thread_for(jenv env);
void java_thread_detached(void);
uint32_t java_local(struct jthread *j, void *host);
uint32_t java_global(void *host, int kind);
void *java_host(uint32_t reference);
uint32_t java_frame_begin(struct jthread *j); /* what java_frame_end wants: every reference made since then goes */
void java_frame_end(struct jthread *j, uint32_t frame);
unsigned java_parse(const char *signature, char *types, unsigned room, char *result);
uint32_t java_tables(void);                   /* the program's table of functions */
void java_floats_for_java(struct jthread *j);
void java_floats_for_program(struct jthread *j);

struct java_vm {
    jenv host;
    uint32_t guest;
    int ended;
    void *library;
};
extern struct java_vm java;
extern int java_messages;
void java_tell(void);

int java_register_natives(struct jthread *j, void *class, uint32_t methods, int count);
void java_follow_libraries(void);
void java_make_executable(void);

#endif
