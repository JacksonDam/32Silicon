// sdk: 10.6
// link: $SDK/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
/* Java methods of every result type, called in every way with arguments of every type, and fields of every type. */
#include "java/java_test.h"

#define ALL_TYPES(X) \
    X(Z, Boolean, jboolean, z) X(B, Byte, jbyte, b) X(C, Char, jchar, c) X(S, Short, jshort, s) X(I, Int, jint, i) X(J, Long, jlong, j) \
    X(F, Float, jfloat, f) X(D, Double, jdouble, d)

#define ARGUMENTS "(ZBCSIJFDLjava/lang/Object;)"
#define VALUES JNI_TRUE, (jbyte)-3, (jchar)0x20ac, (jshort)-300, (jint)70000, (jlong)-5000000000LL, 1.5f, -2.25, text
#define SEEN " true -3 8364 -300 70000 -5000000000 1.5 -2.25 text"

static jclass values, child;
static jfieldID seen;
static jobject text, object;
static jvalue list[9];

static int saw(const char *who)
{
    char expected[200];
    snprintf(expected, sizeof(expected), "%s" SEEN, who);
    NO_EXCEPTION();
    int same = java_says(env, (*env)->GetStaticObjectField(env, values, seen), expected);
    (*env)->SetStaticObjectField(env, values, seen, NULL);
    return same;
}

#define VA_FORMS(letter, Name, type, member) \
    static type va_##Name(jobject o, jmethodID m, ...) \
    { \
        va_list va; \
        va_start(va, m); \
        type r = (*env)->Call##Name##MethodV(env, o, m, va); \
        va_end(va); \
        return r; \
    } \
    static type va_static_##Name(jclass c, jmethodID m, ...) \
    { \
        va_list va; \
        va_start(va, m); \
        type r = (*env)->CallStatic##Name##MethodV(env, c, m, va); \
        va_end(va); \
        return r; \
    } \
    static type va_nonvirtual_##Name(jobject o, jclass c, jmethodID m, ...) \
    { \
        va_list va; \
        va_start(va, m); \
        type r = (*env)->CallNonvirtual##Name##MethodV(env, o, c, m, va); \
        va_end(va); \
        return r; \
    }
ALL_TYPES(VA_FORMS)
VA_FORMS(L, Object, jobject, l)

static void va_void(int kind, jobject o, jmethodID m, ...)
{
    va_list va;
    va_start(va, m);
    if (kind == 0) (*env)->CallVoidMethodV(env, o, m, va);
    if (kind == 1) (*env)->CallNonvirtualVoidMethodV(env, o, values, m, va);
    if (kind == 2) (*env)->CallStaticVoidMethodV(env, values, m, va);
    va_end(va);
}

static jobject va_new(jclass c, jmethodID m, ...)
{
    va_list va;
    va_start(va, m);
    jobject o = (*env)->NewObjectV(env, c, m, va);
    va_end(va);
    return o;
}

static const jvalue plain[] = {{.z = 1}, {.b = -3}, {.c = 0x20ac}, {.s = -300}, {.i = 70000}, {.j = -5000000000LL}, {.f = 1.5f}, {.d = -2.25}};
static const jvalue turned[] = {{.z = 0}, {.b = 3}, {.c = 0x20ad}, {.s = 300}, {.i = -70000}, {.j = 5000000000LL}, {.f = -1.5f}, {.d = 2.25}};

static void methods(void)
{
    int n = 0;
#define EACH(letter, Name, type, member) { \
        jmethodID m = (*env)->GetMethodID(env, values, "give" #letter, ARGUMENTS #letter); \
        jmethodID s = (*env)->GetStaticMethodID(env, values, "staticGive" #letter, ARGUMENTS #letter); \
        CHECK(m && s); \
        type a = plain[n].member, b = turned[n].member; \
        CHECK((*env)->Call##Name##Method(env, object, m, VALUES) == b); CHECK(saw("Child")); \
        CHECK(va_##Name(object, m, VALUES) == b); CHECK(saw("Child")); \
        CHECK((*env)->Call##Name##MethodA(env, object, m, list) == b); CHECK(saw("Child")); \
        CHECK((*env)->CallNonvirtual##Name##Method(env, object, values, m, VALUES) == a); CHECK(saw("Values")); \
        CHECK(va_nonvirtual_##Name(object, values, m, VALUES) == a); CHECK(saw("Values")); \
        CHECK((*env)->CallNonvirtual##Name##MethodA(env, object, values, m, list) == a); CHECK(saw("Values")); \
        CHECK((*env)->CallStatic##Name##Method(env, values, s, VALUES) == a); CHECK(saw("static")); \
        CHECK(va_static_##Name(values, s, VALUES) == a); CHECK(saw("static")); \
        CHECK((*env)->CallStatic##Name##MethodA(env, values, s, list) == a); CHECK(saw("static")); \
        ++n; \
    }
    ALL_TYPES(EACH)
#undef EACH
    jmethodID m = (*env)->GetMethodID(env, values, "giveL", ARGUMENTS "Ljava/lang/Object;");
    jmethodID s = (*env)->GetStaticMethodID(env, values, "staticGiveL", ARGUMENTS "Ljava/lang/Object;");
    CHECK(java_says(env, (*env)->CallObjectMethod(env, object, m, VALUES), "child of text"));
    CHECK(java_says(env, va_Object(object, m, VALUES), "child of text"));
    CHECK(java_says(env, (*env)->CallObjectMethodA(env, object, m, list), "child of text"));
    CHECK(java_says(env, (*env)->CallNonvirtualObjectMethod(env, object, values, m, VALUES), "text"));
    CHECK(java_says(env, va_nonvirtual_Object(object, values, m, VALUES), "text"));
    CHECK(java_says(env, (*env)->CallNonvirtualObjectMethodA(env, object, values, m, list), "text"));
    CHECK(java_says(env, (*env)->CallStaticObjectMethod(env, values, s, VALUES), "text"));
    CHECK(java_says(env, va_static_Object(values, s, VALUES), "text"));
    CHECK(java_says(env, (*env)->CallStaticObjectMethodA(env, values, s, list), "text"));
    m = (*env)->GetMethodID(env, values, "giveV", ARGUMENTS "V");
    s = (*env)->GetStaticMethodID(env, values, "staticGiveV", ARGUMENTS "V");
    (*env)->CallVoidMethod(env, object, m, VALUES);
    CHECK(saw("Child"));
    va_void(0, object, m, VALUES);
    CHECK(saw("Child"));
    (*env)->CallVoidMethodA(env, object, m, list);
    CHECK(saw("Child"));
    (*env)->CallNonvirtualVoidMethod(env, object, values, m, VALUES);
    CHECK(saw("Values"));
    va_void(1, object, m, VALUES);
    CHECK(saw("Values"));
    (*env)->CallNonvirtualVoidMethodA(env, object, values, m, list);
    CHECK(saw("Values"));
    (*env)->CallStaticVoidMethod(env, values, s, VALUES);
    CHECK(saw("static"));
    va_void(2, values, s, VALUES);
    CHECK(saw("static"));
    (*env)->CallStaticVoidMethodA(env, values, s, list);
    CHECK(saw("static"));
    m = (*env)->GetMethodID(env, values, "secret", "(I)I");
    EQUAL((*env)->CallIntMethod(env, object, m, 14), 42);
}

static void fields(jobject made)
{
    int n = 0;
#define EACH(letter, Name, type, member) { \
        jfieldID f = (*env)->GetFieldID(env, values, #member, #letter), s = (*env)->GetStaticFieldID(env, values, "static" #letter, #letter); \
        CHECK(f && s); \
        CHECK((*env)->Get##Name##Field(env, made, f) == plain[n].member); \
        (*env)->Set##Name##Field(env, object, f, turned[n].member); \
        CHECK((*env)->Get##Name##Field(env, object, f) == turned[n].member); \
        CHECK((*env)->GetStatic##Name##Field(env, values, s) == 0); \
        (*env)->SetStatic##Name##Field(env, values, s, plain[n].member); \
        CHECK((*env)->GetStatic##Name##Field(env, child, s) == plain[n].member); \
        ++n; \
    }
    ALL_TYPES(EACH)
#undef EACH
    jfieldID f = (*env)->GetFieldID(env, values, "l", "Ljava/lang/Object;"), s = (*env)->GetStaticFieldID(env, values, "staticL", "Ljava/lang/Object;");
    CHECK(java_says(env, (*env)->GetObjectField(env, made, f), "text"));
    (*env)->SetObjectField(env, object, f, text);
    (*env)->SetStaticObjectField(env, values, s, text);
    CHECK(java_says(env, (*env)->CallObjectMethod(env, object, (*env)->GetMethodID(env, values, "fields", "()Ljava/lang/String;")),
                    "fields false 3 8365 300 -70000 5000000000 -1.5 2.25 text"));
    CHECK(java_says(env, java_static_string(values, "staticFields"), "static fields" SEEN));
    CHECK(f == (*env)->GetFieldID(env, child, "l", "Ljava/lang/Object;"));
}

static void reflection(void)
{
    jmethodID m = (*env)->GetMethodID(env, values, "giveJ", ARGUMENTS "J"), back;
    jobject reflected = (*env)->ToReflectedMethod(env, values, m, JNI_FALSE);
    back = (*env)->FromReflectedMethod(env, reflected);
    CHECK(back == m);
    CHECK((*env)->CallLongMethod(env, object, back, VALUES) == 5000000000LL);
    CHECK(saw("Child"));
    /* a method that was never asked for by its signature */
    jclass classes = java_class("java/lang/Class");
    jmethodID all = (*env)->GetMethodID(env, classes, "getMethod", "(Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;");
    jobjectArray types = (*env)->NewObjectArray(env, 2, classes, NULL);
    jobject whole = (*env)->GetStaticObjectField(env, java_class("java/lang/Long"),
                                                 (*env)->GetStaticFieldID(env, java_class("java/lang/Long"), "TYPE", "Ljava/lang/Class;"));
    (*env)->SetObjectArrayElement(env, types, 0, whole);
    (*env)->SetObjectArrayElement(env, types, 1, whole);
    jobject max = (*env)->CallObjectMethod(env, java_class("java/lang/Math"), all, (*env)->NewStringUTF(env, "max"), types);
    NO_EXCEPTION();
    back = (*env)->FromReflectedMethod(env, max);
    CHECK(back != NULL);
    CHECK((*env)->CallStaticLongMethod(env, java_class("java/lang/Math"), back, 1LL << 40, 3LL) == 1LL << 40);
    jfieldID f = (*env)->GetFieldID(env, values, "j", "J");
    CHECK((*env)->FromReflectedField(env, (*env)->ToReflectedField(env, values, f, JNI_FALSE)) == f);
}

static void kinds_of_classes(void)
{
    CHECK((*env)->IsSameObject(env, (*env)->GetSuperclass(env, child), values));
    CHECK((*env)->GetSuperclass(env, java_class("java/lang/Object")) == NULL);
    CHECK((*env)->IsAssignableFrom(env, child, values));
    CHECK(!(*env)->IsAssignableFrom(env, values, child));
    CHECK((*env)->IsInstanceOf(env, object, values));
    CHECK(!(*env)->IsInstanceOf(env, text, values));
    CHECK((*env)->IsInstanceOf(env, NULL, values));
    CHECK((*env)->IsSameObject(env, (*env)->GetObjectClass(env, object), child));
    jobject empty = (*env)->AllocObject(env, values);
    CHECK((*env)->GetIntField(env, empty, (*env)->GetFieldID(env, values, "i", "I")) == 0);
    unsigned k = 0;
    while (strcmp(classes[k].path, "t/Child.class")) ++k;
    jobject loader = (*env)->CallStaticObjectMethod(env, java_class("java/lang/ClassLoader"),
        (*env)->GetStaticMethodID(env, java_class("java/lang/ClassLoader"), "getSystemClassLoader", "()Ljava/lang/ClassLoader;"));
    CHECK(!(*env)->DefineClass(env, "t/Child", loader, (const jbyte *)classes[k].bytes, (jsize)classes[k].size));
    jthrowable twice = (*env)->ExceptionOccurred(env);
    (*env)->ExceptionClear(env);
    CHECK((*env)->IsInstanceOf(env, twice, java_class("java/lang/LinkageError")));
    CHECK(!(*env)->FindClass(env, "t/Nowhere"));
    CHECK((*env)->ExceptionCheck(env));
    (*env)->ExceptionClear(env);
    jmethodID none = (*env)->GetMethodID(env, values, "nothing", "()I");
    CHECK(!none);
    CHECK((*env)->ExceptionCheck(env));
    (*env)->ExceptionClear(env);
    EQUAL((*env)->CallIntMethod(env, object, none), 0); /* a crash on a Mac */
}

int main(void)
{
    java_start("java_calls");
    values = java_class("t/Values");
    child = java_class("t/Child");
    seen = (*env)->GetStaticFieldID(env, values, "seen", "Ljava/lang/String;");
    text = (*env)->NewStringUTF(env, "text");
    memcpy(list, plain, sizeof(plain));
    list[8].l = text;
    object = (*env)->NewObject(env, child, (*env)->GetMethodID(env, child, "<init>", "()V"));
    CHECK(object != NULL);
    jmethodID make = (*env)->GetMethodID(env, values, "<init>", ARGUMENTS "V");
    methods();
    fields((*env)->NewObject(env, values, make, VALUES));
    jobject second = va_new(values, make, VALUES), third = (*env)->NewObjectA(env, values, make, list);
    jmethodID describe = (*env)->GetMethodID(env, values, "fields", "()Ljava/lang/String;");
    CHECK(java_says(env, (*env)->CallObjectMethod(env, second, describe), "fields" SEEN));
    CHECK(java_says(env, (*env)->CallObjectMethod(env, third, describe), "fields" SEEN));
    reflection();
    kinds_of_classes();
    NO_EXCEPTION();
    java_done("java_calls");
    return 0;
}
