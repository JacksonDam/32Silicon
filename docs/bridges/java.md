# Java

Programs of the time embed Java through the invocation interface of the Java Native Interface (JNI): they call `JNI_CreateJavaVM` in `JavaVM.framework` and do the rest through two tables of functions, `JNIEnv` and `JavaVM`. macOS has no Java any more. These bridges give the program both tables (JNI 1.6) and have a 64-bit Java carry them out that the user has installed. There is no Java for i386.

| File | What it does |
|---|---|
| `java_vm.c` | finds and starts Java, its options, the `JavaVM` table |
| `java.c` | the `JNIEnv` table: references, methods, fields, strings, arrays, buffers |
| `java_natives.c` | functions of the program that Java calls, and libraries that Java code loads |
| `../cpu/shared_faults.c` | who gets a fault, the program, the translator or Java |

It is written from the JNI and JVMTI specifications and the headers of the 10.6 SDK.

## Which Java

The folder in `S32_JAVA`, and no other, if that is set (`none` for no Java). Otherwise the one in `JAVA_HOME`. Otherwise the oldest of those in `~/Library/Java/JavaVirtualMachines`, `/Library/Java/JavaVirtualMachines`, `/System/Library/Java/JavaVirtualMachines`, Homebrew, SDKMAN and the browser plug-in: the programs were written for Java 1.6 and before, and every version since has left something out.

- `libjvm.dylib` has to be for the processor of the runtime: arm64 on Apple silicon, x86_64 on Intel Macs. This is read from the file before it is opened.
- macOS's `JavaVM.framework`, `/usr/bin/java` and `/usr/libexec/java_home` can ask the user to install Java. The runtime opens none of them. `dlopen`, `dlsym` and `CFBundle` calls for the framework are answered here.
- Without a Java, `JNI_CreateJavaVM` returns `JNI_ERR` with both pointers NULL, and one line in the log says that Java is needed, for which processor, and where it was looked for.

## Options

Programs pass options that a later Java refuses, which would keep it from starting. Unknown `-XX` options are ignored, and options that say which VM to use (`-client`, `-server`, `-d32`), that were removed (`-Xincgc`, `-XX:MaxPermSize`, the CMS collector, `-Djava.security.manager` from 24 on) or that name the framework's folder are left out, each with a line in the log. From Java 9 on:

- `-Xbootclasspath/p:` cannot replace classes of Java. The archives that exist go behind them (`/a:`).
- The archives in the folders of `-Djava.ext.dirs` go into the class path.
- The packages that old code reaches into by reflection (`java.lang`, `java.util`, `java.io` and a few more) are opened.

A thread stack under 1 MB (`-Xss256k`) becomes 1 MB, since 64-bit frames are larger. For the same reason a thread that the program makes gets a host stack of twice the size it asks for, and at least 1 MB: Java's code runs on it.

The `vfprintf` function of the program gets Java's messages at the end of the JNI call in which they came, because the VM writes them in states in which a thread cannot run the program's code. `exit` and `abort` are called when the VM ends the process; `System.exit` runs what the program registered with `atexit`.

## References, methods and fields

- A reference is a number for the program: the place in a table, a count that tells an old reference from the next one in that place, and its kind. The local ones hang together in frames, one for each native method that runs and one for each `PushLocalFrame`, and go with them. A reference that is no longer there becomes null, with one line in the log.
- Methods and fields get numbers too. A method keeps the types of its parameters, which the three forms of each call need: on the stack and in a `va_list` a `float` arrives as a `double`, in a `jvalue` it does not; `jlong` and `jdouble` take two words. All three end in the host's `…A` function. For a method that comes from `FromReflectedMethod` the types are asked of Java.
- Each thread has a `JNIEnv` that leads to the host's. A thread that uses Java without being attached is attached as a daemon, with a line in the log.

## Strings, arrays and buffers

Java's heap lies outside the memory a program can reach, so `Get…Chars`, `Get…ArrayElements` and the critical forms always give a copy and say so in `isCopy`. `Release` copies back with mode 0 and `JNI_COMMIT`, not with `JNI_ABORT`, also while an exception waits.

`NewDirectByteBuffer` makes a buffer over the program's memory. Of a buffer that Java allocated, `GetDirectBufferAddress` maps the same pages into the program's memory, until the buffer is collected.

## Native methods

`RegisterNatives` makes a libffi closure for each pair of function and signature. It may run on a thread that Java made, which gets a guest stack the first time.

`System.load` and `System.loadLibrary` with an i386 library go to the program's loader. For that the runtime puts its functions where Java's `libjava.dylib` keeps the addresses of `JVM_LoadLibrary`, `JVM_FindLibraryEntry` and `JVM_UnloadLibrary`. The signature of a function found by its name (`Java_pkg_Class_method`) comes from the VM itself, which announces each method it binds (the JVMTI event `NativeMethodBind`).

## Faults

HotSpot needs `SIGSEGV`, `SIGBUS`, `SIGFPE` and `SIGILL`: its code reads through null pointers on purpose, and closed pages stop its threads and mark the end of a stack. When it starts, it installs handlers over those of the runtime and passes on to them what it does not know.

The runtime puts its handlers back in front, because they leave through a jump, which must not happen inside another handler. They deal with what is the translator's and with faults in translated code, and offer everything else to Java's handler. If Java passes it back, it is the program's: `si_errno` of the signal is marked while it is offered, so the runtime knows its fault when it returns. In a program that never starts Java, nothing is different.

`SIGPIPE` and `SIGXFSZ` go back to the default before Java starts. It ignores them, but not when it finds a handler, and that of the run's record would end the program at the first closed socket.

Java needs the processor's usual rounding and precision. On Intel Macs they are set for each call into Java and the program's come back after it; on Apple silicon the program's exist only while its translated code runs.

## Limits

- The class files and the behaviour are those of the installed Java. Programs that look for `rt.jar`, `tools.jar` or `java.version` 1.6 may not find what they expect.
- JVMTI, JAWT, `JavaNativeFoundation` and the Cocoa classes of the old framework are not there for programs.
- A native method that needs the main thread, such as one that makes a window, waits for ever if the main thread waits in Java for it.
- The x86_64 build is made from the same code, but only starting without a Java has been tested on it.

## Tests

`java_calls`, `java_data`, `java_natives`, `java_references`, `java_faults` and `java_start` print what went wrong and then one line. On a Mac without a Java for the runtime's processor they check the refusal, and look through the usual folders themselves: if there is one, they fail. `java_missing` runs with `S32_JAVA=none`. Their Java classes are in `tests/guest/java/t`; after a change, `python3 tests/guest/java/make.py JAVA_HOME` compiles them into `classes.h`, so building the tests needs no Java.
