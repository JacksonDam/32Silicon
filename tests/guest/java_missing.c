// sdk: 10.6
// link: $SDK/System/Library/Frameworks/JavaVM.framework/Versions/A/JavaVM
/* Without a Java the program gets the error it expects, and goes on. */
#include <CoreFoundation/CoreFoundation.h>
#include <JavaVM/jni.h>
#include <dlfcn.h>
#include <stdio.h>

int main(void)
{
    JavaVM *vm = (JavaVM *)1;
    JNIEnv *env = (JNIEnv *)1;
    JavaVMOption option = {"-Xmx32m", NULL};
    JavaVMInitArgs args = {JNI_VERSION_1_4, 1, &option, JNI_TRUE};
    jsize count = 5;
    printf("default arguments: %d\n", (int)JNI_GetDefaultJavaVMInitArgs(&args));
    printf("create: %d, vm %p, env %p\n", (int)JNI_CreateJavaVM(&vm, (void **)&env, &args), (void *)vm, (void *)env);
    printf("again: %d\n", (int)JNI_CreateJavaVM(&vm, (void **)&env, &args));
    printf("created: %d, %d\n", (int)JNI_GetCreatedJavaVMs(&vm, 1, &count), (int)count);
    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, CFSTR("/System/Library/Frameworks/JavaVM.framework"), kCFURLPOSIXPathStyle, true);
    CFBundleRef bundle = CFBundleCreate(NULL, url);
    if (bundle && CFBundleGetFunctionPointerForName(bundle, CFSTR("JNI_CreateJavaVM")) != (void *)JNI_CreateJavaVM) printf("another function in the bundle\n");
    if (bundle && CFBundleGetFunctionPointerForName(bundle, CFSTR("JNI_Nothing"))) printf("a function that is not there\n");
    void *library = dlopen("/System/Library/Frameworks/JavaVM.framework/Libraries/libjvm.dylib", RTLD_LAZY);
    printf("library: %d, function %d, no function %d\n", library != NULL, library && dlsym(library, "JNI_CreateJavaVM") == (void *)JNI_CreateJavaVM,
           library && dlsym(library, "JNI_Nothing") == NULL);
    return 0;
}
