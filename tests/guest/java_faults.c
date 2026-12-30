// sdk: 10.6
// link: $SDK/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
/* Java lives on faults: null pointers and the end of the stack reach it as signals. So may the program, which has handlers
   from before the VM started and new ones after, and both must get theirs. */
#include "java/java_test.h"
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>

enum { PAGE = 0x4000 }; /* a page of Apple silicon */

static jclass faults;
static sigjmp_buf back;
static volatile int caught, opened;
static char *closed, *never; /* pages: one that is opened again and one that is not */
static jmethodID nulls, overflows, divisions, garbage;

/* opens the page, as a program does that watches memory, or jumps away from anything else */
static void handler(int sig, siginfo_t *info, void *context)
{
    if (closed && (char *)info->si_addr >= closed && (char *)info->si_addr < closed + PAGE) {
        ++opened;
        mprotect(closed, PAGE, PROT_READ | PROT_WRITE);
        return;
    }
    caught = sig;
    siglongjmp(back, 1);
}

static void handle(void)
{
    struct sigaction a;
    memset(&a, 0, sizeof(a));
    a.sa_sigaction = handler;
    a.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &a, NULL);
    sigaction(SIGBUS, &a, NULL);
    sigaction(SIGFPE, &a, NULL);
    sigaction(SIGILL, &a, NULL);
}

static volatile size_t length;
static int *volatile nowhere;

static void ours(int line)
{
    int right = 0;
    caught = opened = 0;
    if (!sigsetjmp(back, 1)) *nowhere = 1;
    right += caught == SIGSEGV || caught == SIGBUS;
    caught = 0;
    if (!sigsetjmp(back, 1)) length = strlen(never); /* in a function of macOS */
    right += caught == SIGSEGV || caught == SIGBUS;
    caught = 0;
    if (!sigsetjmp(back, 1)) __asm__ volatile("idivl %0" : : "r"(0), "a"(1), "d"(0));
    right += caught == SIGFPE;
    caught = 0;
    if (!sigsetjmp(back, 1)) __asm__ volatile("ud2");
    right += caught == SIGILL;
    if (right != 4) printf("line %d: %d faults of 4\n", line, right);
    for (int k = 0; k < 10; ++k) {
        mprotect(closed, PAGE, PROT_NONE);
        closed[k] = (char)k;
    }
    if (opened != 10 || closed[0] != 0 || closed[9] != 9) printf("line %d: %d pages opened of 10\n", line, opened);
}

static void javas(JNIEnv *e, int line)
{
    jint n = (*e)->CallStaticIntMethod(e, faults, nulls, 1000), o = (*e)->CallStaticIntMethod(e, faults, overflows, 3);
    jint d = (*e)->CallStaticIntMethod(e, faults, divisions, 0);
    if (n != 1000 || o != 3 || d != 1000 || (*e)->ExceptionCheck(e)) printf("line %d: Java caught %d of 1000, %d of 3, %d of 1000\n", line, (int)n, (int)o, (int)d);
}

/* called so often that the VM makes code for it while faults of ours come in between */
static jint JNICALL add(JNIEnv *e, jclass c, jint a, jint b)
{
    if (b < 5) {
        ours(__LINE__);
        javas(e, __LINE__);
        ours(__LINE__);
    } else if (b % 50 == 0 && !sigsetjmp(back, 1)) *nowhere = 1;
    return a + b;
}

static void *other_thread(void *unused)
{
    JNIEnv *e = NULL;
    EQUAL((*vm)->AttachCurrentThread(vm, (void **)&e, NULL), JNI_OK);
    javas(e, __LINE__);
    ours(__LINE__);
    javas(e, __LINE__);
    EQUAL((*vm)->DetachCurrentThread(vm), JNI_OK);
    ours(__LINE__);
    return NULL;
}

static void *depth(void *size)
{
    JNIEnv *e = NULL;
    (*vm)->AttachCurrentThread(vm, (void **)&e, NULL);
    jint r = (*e)->CallStaticIntMethod(e, faults, (*e)->GetStaticMethodID(e, faults, "depth", "()I"));
    (*vm)->DetachCurrentThread(vm);
    return (void *)(long)r;
}

/* a program that has Java compile something gives that thread a large stack */
static void stacks(void)
{
    void *small = NULL, *large = NULL;
    pthread_t t;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_create(&t, &attr, depth, NULL);
    pthread_join(t, &small);
    pthread_attr_setstacksize(&attr, 16 << 20);
    pthread_create(&t, &attr, depth, NULL);
    pthread_join(t, &large);
    if ((long)small < 1000 || (long)large < 8 * (long)small) WRONG("%ld calls deep with 512 KB and %ld with 16 MB", (long)small, (long)large);
}

static void exceptions(void)
{
    jclass io = java_class("java/io/IOException"), throwable = java_class("java/lang/Throwable");
    (*env)->CallStaticVoidMethod(env, faults, (*env)->GetStaticMethodID(env, faults, "raise", "(Ljava/lang/String;)V"), (*env)->NewStringUTF(env, "from Java"));
    jthrowable t = (*env)->ExceptionOccurred(env);
    CHECK(t != NULL);
    (*env)->ExceptionDescribe(env); /* to stderr */
    (*env)->ExceptionClear(env);
    CHECK((*env)->IsInstanceOf(env, t, io));
    jmethodID message = (*env)->GetMethodID(env, throwable, "getMessage", "()Ljava/lang/String;");
    CHECK(java_says(env, (*env)->CallObjectMethod(env, t, message), "from Java"));
    EQUAL((*env)->Throw(env, t), 0);
    CHECK((*env)->ExceptionCheck(env));
    (*env)->ExceptionClear(env);
    CHECK((*env)->ExceptionOccurred(env) == NULL);
}

int main(void)
{
    handle();
    closed = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    never = mmap(NULL, PAGE, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
    ours(__LINE__);
    java_start("java_faults");
    faults = (*env)->NewGlobalRef(env, java_class("t/Faults"));
    nulls = (*env)->GetStaticMethodID(env, faults, "nulls", "(I)I");
    overflows = (*env)->GetStaticMethodID(env, faults, "overflows", "(I)I");
    divisions = (*env)->GetStaticMethodID(env, faults, "divisions", "(I)I");
    garbage = (*env)->GetStaticMethodID(env, faults, "garbage", "()I");
    ours(__LINE__);
    javas(env, __LINE__);
    ours(__LINE__);
    signal(SIGSEGV, SIG_DFL);
    signal(SIGBUS, SIG_DFL);
    javas(env, __LINE__);
    handle();
    ours(__LINE__);
    javas(env, __LINE__);
    EQUAL((*env)->CallStaticIntMethod(env, faults, garbage), 400000);
    static const JNINativeMethod native = {"add", "(II)I", add};
    jclass natives = java_class("t/Natives");
    (*env)->RegisterNatives(env, natives, &native, 1);
    EQUAL((*env)->CallStaticIntMethod(env, natives, (*env)->GetStaticMethodID(env, natives, "loop", "(I)I"), 20000), 199990000);
    pthread_t t;
    pthread_create(&t, NULL, other_thread, NULL);
    pthread_join(t, NULL);
    stacks();
    exceptions();
    int ends[2];
    pipe(ends);
    close(ends[0]);
    CHECK(write(ends[1], "x", 1) == -1 && errno == EPIPE); /* the VM takes SIGPIPE */
    NO_EXCEPTION();
    java_done("java_faults");
    return 0;
}
