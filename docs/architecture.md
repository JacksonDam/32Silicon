# Architecture

```
src/main.c          launcher: finds the program, sets up memory, the CPU backend, bridges, loader
src/host.c          opens libs32host.dylib, the part of the arm64 runtime that needs the frameworks (host_library.c is its table)
src/launch.c        reads an app's Info.plist for the launcher
src/imports.c       looks up system functions at their first call, for the stubs that tools/lazy_imports.py writes
src/gmem.c          the 4 GB guest address space and the guest heap
src/loader/         i386 Mach-O loading, binding, initializers, dyld-style lookups
src/cpu/            backend interface, guest threads, crash reports, the compat32 backend
src/interp/         the interpreter (decoder, integer core, x87, SSE/MMX) and the arm64 block translator (jit_*.h)
src/bridge/         host implementations of the macOS libraries the guest imports
src/mgl/            OpenGL on Metal
src/fixes/          fixes for bugs in particular games
src/oldcodecs/      Sorenson Video and QDesign Music through FFmpeg
runtime/            guest-side i386 code: libs32.dylib, headers for the C++ runtime, the configurations of Python 2.3 and 2.7 and OpenSSL
app/                the 32Silicon app
src/selftest.c      differential CPU fuzzing (32silicon --selftest fuzz)
tools/              build scripts, bridge generators, i386ld.py (the i386 linker), import_census.py
tests/              guest test programs, test runner, fuzz driver, unit tests for x87/SSE
```

## Two files on arm64

The arm64 runtime is `32silicon`, which needs only libSystem and libobjc, and `libs32host.dylib` with every bridge that needs a framework. `CORE_SOURCES` in the `Makefile` lists what goes into the first; it reaches the second only through the table in `src/host.h`. The library is looked for beside the runtime, then where an app keeps the guest libraries (`Resources/Runtime/i386`, `SharedSupport/32Silicon/Runtime`), so whoever copies the runtime folder has it. The x86_64 build is still one file. See "Starting a program" in [performance.md](performance.md) for the reason.

## Guest memory

The guest sees a flat 32-bit address space. On the host it is a 4 GB window starting at `gmem_base`:

- **x86_64 build:** `gmem_base` is 0. The executable reserves 0x1000–0x100000000 with a zero-fill `__LEGACY` segment, made of 1 MB pieces so that old linkers' "huge" pass leaves it in place. Its own `__TEXT` sits at 0x100000000. compat32 requires this identity mapping, because the CPU executes the guest's addresses directly.
- **arm64 build:** macOS enforces a 4 GB `__PAGEZERO` on arm64 executables; a process linked with a smaller one is killed. The window is therefore mapped anywhere, and guest address `a` is host address `gmem_base + a`.

Bridge code must convert addresses with `g2h()` and `gp()` (guest to host; `gp(0)` is NULL), and `h2g()` the other way. It must never cast a guest address to a pointer. This is the main rule that keeps a native arm64 host possible. The page table in `gmem.c` tracks guest protections. In the identity build those are real host protections. In the offset build they are bookkeeping only, because arm64 host pages are 16 KB and guest pages are 4 KB.

| Range | Use |
|---|---|
| 0x00000000–0x00000fff | always unmapped |
| image addresses | executables at their linked address; dylibs at theirs if free, otherwise slid |
| from 0x10000000 up | `mmap`-style allocations, the guest heap's 4 MB arenas, slid dylibs |
| below 0xf0000000, downwards | guest thread stacks with 64 KB guards |
| 0xf0000000–0xf3ffffff | handles: 16-byte guest proxies standing for host objects (CF, Objective-C) |
| 0xff000000–0xff0fffff | bridge stubs, 16 bytes each, 65,536 of them |
| 0xff100000–0xff10ffff | runtime code: the exit stub, compat32's mode-switch pads |
| 0xff110000–0xff20ffff | bridge data: guest copies of `__sF`, `_DefaultRuneLocale`, and so on |

The guest heap (`gmalloc`) uses size classes with 16-byte headers, so every block is 16-byte aligned as on real macOS. Large blocks get their own mapping; what a reused one contains depends on the macOS version the program was linked for ([`performance.md`](performance.md), "Large blocks").

The malloc zone API (`src/bridge/malloc_zone.c`) puts real version-6 `malloc_zone_t` structures in guest memory, on their own page: the default zone, the purgeable zone and any `malloc_create_zone` zone, all served by the guest heap through bridge callbacks. Until a program asks for a zone, `malloc` and `free` go straight to the guest heap. After that they go through the default zone's function pointers, calling the heap directly while those are still the runtime's own and the guest's replacements once it has patched them (as Chrome does to catch allocation failures). `free`, `realloc` and `malloc_size` find the owning zone as macOS does: blocks of created zones are tracked by address, other heap blocks belong to the default zone, and anything else is offered to the registered guest zones' `size` callbacks.

## Calling between guest and host

**Guest to host.** Every bridged function or data symbol gets a stub address. Binding writes that address into the guest's pointer, lazy pointer or jump-table entry. A call reaches the host as follows:

- **compat32:** the stub is real i386 code, `push id; ljmp gateway`. The 64-bit gateway (`compat32.S`) switches stacks and calls `bridge_dispatch`. It then returns to the guest through a 32-bit landing pad. The mode-guard probes in the pads detect a far jump that Rosetta resumed in the wrong mode, and redo it; this is PopSilicon's fix for crashes when Rosetta flushes its code cache. A fault in 32-bit code is a host signal (`compat32.m`): the program's own handler runs with the registers from the signal context, and what it leaves in its context is put back. The gateway has unwind information, so a host exception can pass through the guest frames of a callback.
- **interp:** every stub is 16 `nop`s. The run loop, and translated code, dispatch the id of a stub entered at its start. A program that hooks a system function by overwriting its first instructions with a jump (mach_override and similar) sees relocatable `nop`s: once a stub's first bytes are no longer `nop`s its code runs as guest code, and entering a stub after its first byte (the hook's trampoline returning past the relocated instructions) dispatches the stub's bridge. Translated direct calls to leaf bridges check the stub when they are translated, so a hook is only honoured there in code translated after it.

A bridge receives a `struct gcall`. It holds the argument words (`args`, already host-addressable) and the caller's stack pointer and return address. It returns `eax`/`edx`, an optional x87 `st0` value (`RD()` for float and double results), and a callee-pop count for struct-return functions. Variadic functions read their arguments straight from the guest stack (`struct gva` in `format.c`).

**Host to guest.** `cpu_call(function, args, n)` runs a guest function to completion and returns `edx:eax`; `cpu_call_fp` also pops `st0`. Calls nest: a bridge can call a guest callback, which can call another bridge, and so on. Each nested frame is built below the guest stack pointer at the point of the outer bridge call. A guest function returns to `EXIT_STUB`, which ends the backend's run loop.

## Threads

Each host thread that runs guest code has a `struct gthread`. It holds:
- a guest stack: 8 MB for the main thread, and the requested size (default 512 KB) for threads created with `pthread_create`;
- a 1 KB TSD block, which is also `%gs`'s base in the interpreter;
- the thread's guest `errno`.

`pthread_create` starts a real host thread and enters the guest start routine with `cpu_call`. Guest mutexes, condition variables and rwlocks map to host objects by guest address, including statically initialised ones. `pthread_once`, keys and the `OSAtomic`/`OSSpinLock` families operate on guest memory.

Mac OS X let any thread make and change windows; today only the main thread may. Such a call from another thread is handed to the main thread, and the caller waits for it (`bridge/main_jobs.c`). The main thread may itself be waiting for that caller at the time, so it does the work from inside its waits for a mutex, a Mach semaphore or a Multiprocessing Services object and then goes on waiting. The program sees no extra wakeup, and none is lost: `semaphore_signal_all` and `semaphore_signal_thread` leave no count behind, so what they do while the main thread is out of the kernel's wait is kept until it is back. A wait for a condition variable or for the end of a thread doesn't do this yet.

## Loader

`loader.c` maps segments, then rebases a slid image. Compressed images are rebased with their rebase opcodes; classic ones with local relocations, including scattered ones, and with local indirect pointers. It then binds:

- **Compressed images:** bind and lazy-bind opcodes, all resolved eagerly.
- **Classic images:** indirect symbols in pointer sections and self-modifying `__jump_table` stubs, plus external relocations. For external relocations it uses dyld's own rules for prebound images and weak definitions.

Lookups follow two-level namespace ordinals. A dependency that resolves to an i386 file is searched there first, including its re-exports; anything else goes to the bridges. System paths (`/usr/lib`, `/System`) never load as guest code unless `S32_GUEST_LIBRARIES` supplies a replacement.

Initializers (`__mod_init_func`, `LC_ROUTINES`) run depth-first, each dependency before the image that needs it. They receive the usual argc, argv, envp, apple and `ProgramVars`. The program is then entered in one of two ways:
- **`LC_MAIN`:** call `main`, then `exit`.
- **`LC_UNIXTHREAD`:** jump to `start` on a kernel-style stack, so old crt1 code runs unchanged. A classic image's `__dyld` section gets a `_dyld_func_lookup` that answers from the bridge table.

**Steam's old Mac DRM wrapper:** it adds a module initializer in a `__STEAM` segment that reads Mac OS X 10.4's dyld globals at a fixed address. The loader skips that initializer and runs the one it displaced, the same way PopSilicon does. Zuma Deluxe's wrapper also changes 4 bytes of crt's `check_cxa_atexit`, which the skipped stub presumably repairs at runtime. That probe only runs while keymgr slot 14 (gcc's `darwin-crt3.c` atexit list) is empty, so the runtime starts the slot in the state a passing probe leaves: `__cxa_atexit` marked working, with pointers to the bridged `__cxa_atexit`, `__cxa_finalize` and `atexit`. The corrupted bytes never run, and every gcc 4.0 binary skips a probe that always passes on 10.4 and later.

## The interpreter and the translator

On arm64 most guest code runs as arm64 code that the block translator writes; [performance.md](performance.md) describes it. The interpreter runs what the translator leaves, and defines what is correct.

- **Decoding:** `decode.c` turns bytes into a `struct insn`, covering prefixes, the ModRM/SIB form, displacement and immediate.
- **Blocks:** `interp.c` decodes straight-line code once, up to a branch, 64 instructions, a page boundary or the stub range, into an array of 64-byte operations, each holding a handler and pre-decoded operands. Handlers end in a guaranteed tail call to the next operation, so the hot paths run without stack frames. Blocks live in a per-thread arena found through a hash on the start `eip`, and direct branches, a 32-entry return-address stack and a per-thread indirect-target cache chain blocks together.
- **Self-modifying code:** each block keeps a copy of its guest bytes and compares it on every entry, so rewritten code is picked up without write tracking. A store into the block that is running takes effect the next time the block is entered.
- **Flags:** a backward pass over each block drops flag computations whose results are overwritten before being read, and compare-and-branch pairs run as one operation. A crash report's `eflags` can therefore show an earlier instruction's flags.
- **Flags:** `interp.c` executes the integer instruction set with lazily computed flags. Add, subtract, logic, increment and decrement record their operands, and flags are only materialised when something reads them. `cond()` has fast paths after `cmp` and `test`.
- **x87 and SSE:** `x87.c` holds x87 values as host doubles, like Box86, but reads and writes the real 80-bit memory format. `sse.c` covers MMX and SSE through SSE4.2 (with `popcnt`). CPUID still reports a Core 2 with SSE through SSSE3, so libraries that pick a code path from CPUID keep the one they were tested with, while code built to use SSE4.1 unconditionally (such as BioShock Infinite) runs.
- **Atomics:** locked read-modify-write instructions use host atomics on guest memory.
- **Faults:** a guest page fault arrives as a host `SIGSEGV` inside the window and is reported with the guest's registers and an EBP-chain backtrace, unless the program handles it. Memory, divide, illegal-instruction, `int3` and privileged-instruction faults go to the program's own handler with the signal, `siginfo` and `mcontext` of real macOS; the handler may change the context, or leave with `siglongjmp`. Faults inside host functions reach it too. This works on the interpreter/JIT backend.
- **Page protections:** they apply per 16 KB host page, and only once a program installs a `SIGSEGV` or `SIGBUS` handler, so older games that write to read-only memory unnoticed keep working. From then on reading a null pointer faults as well, which Mono needs for `NullReferenceException`. A program linked at `0x1000` shares its first host page with page zero: that page is closed, and loads that belong to the program's own code are made from a copy (`src/interp/low_page.c`), at most 4,096 times, after which null reads return zeros again.

**Verification:** `tests/fuzz.py` generates random instruction sequences from templates. They cover integer arithmetic, shifts, bit operations, moves, stack, string, division and multiplication, about 170 SSE–SSSE3 encodings, every SSE4.1 and SSE4.2 encoding with crafted floating-point inputs, rounding modes and strings, and x87 arithmetic, compares and integer conversions. The reference is compat32's real execution: Rosetta's when the cases were recorded, or the processor's on an Intel Mac. The comparison covers registers, the XMM registers, x87 results, memory, and the flags Intel defines for each instruction. By default the native interpreter is checked against the hashed results in `tests/reference`, so no x86 code runs; `--live` compares against compat32 directly. `S32_FUZZ=int,sse,x87,mmx` selects families; `rare`, `sse4` and `mxcsr` (SSE floating point under FTZ, DAZ and the rounding modes, on denormal and near-FLT_MIN/DBL_MIN inputs) run only when named.

**Known differences:**
- **`PTEST` flags (a Rosetta quirk).** Rosetta sets ZF and CF but leaves AF, OF, PF and SF as they were; Intel's manual clears them, and so does the interpreter. Only ZF and CF are compared there.
- **`CMPXCHG` flags (a Rosetta quirk).** Rosetta sets CF, OF, SF, AF and PF from `dest − accumulator`. AMD's manual, QEMU and Bochs all use `accumulator − dest`, and so does the interpreter. Only ZF is compared there.
- **x87 precision.** Real hardware rounds once to 80 bits and again when storing to a double; the interpreter rounds once. For example, `1e300 × 6854262.788546256` comes out 1 ulp apart.
- **x87 C1.** The interpreter doesn't model the "rounded up" status bit, so it is masked.

**Not yet:**
- **Memory ordering between SSE accesses.** Integer accesses are ordered as on x86 (see [Memory ordering](performance.md#memory-ordering-between-threads)). Two SSE, MMX, x87 floating-point or `rep` string accesses are not ordered against each other, so a program that signals another thread with an SSE store alone could still go wrong.
- **Signals.** Unmasked x87 and SSE exceptions never trap, and a raw `int 0x80` ends in a crash report.
- **Jumping across host frames.** `longjmp` and exceptions work within guest code; the guest's own `setjmp`/`longjmp` live in `libs32.dylib`. A jump out of a guest callback that the host is running, such as a `qsort` comparator or an AppKit delegate method, abandons host frames the backends don't yet unwind.
- **80-bit x87 precision.** Results are kept at double precision; see the known differences above.

## Bridges

Each bridge module registers a table of `{name, function}` or `{name, size, initializer}` entries. Variant suffixes such as `$UNIX2003`, `$NOCANCEL` and `$DARWIN_EXTSN` resolve to the base name. Suffixes that change a structure layout must be registered explicitly; today those are `$INODE64` and `_clock$UNIX2003` (microsecond versus legacy clock ticks).

Guest structures with a different layout from the host's are declared in `bridge/gabi.h`. They include `stat`, `stat64`, `dirent`, `tm`, `timeval` and `timespec`, as well as `passwd`, `rusage`, `sigaction` and `Dl_info`. Guest `FILE` objects are 88-byte i386 structures with empty buffers, so the inline `getc` and `putc` macros always fall through to `__srget` and `__swbuf`.

## Objective-C

Guest programs use the legacy i386 runtime ABI (fragile ivars, `__OBJC` segment). The bridge implements that runtime on top of the host's 64-bit one (`src/bridge/objc_*.m`, plus guest code in `runtime/libs32/`).

- **Metadata:** an image observer reads each image's modules, classes, categories, protocols, `__message_refs` and `__cls_refs` before its initializers run, then resolves superclasses (guest or host, across images), attaches categories, fixes class references and calls `+load`.
- **Selectors:** a guest `SEL` is the guest address of its name, unique per name, so `sel_getName` is the identity as on real i386. Each maps to the host `SEL` of the same name.
- **Classes:** a guest class keeps its own `struct objc_class`. A host class appears to the guest as a 48-byte mirror with the same layout (name, superclass and metaclass filled in), so compiled `[super ...]` calls and `cls->name` reads work. Handles to host objects carry their class mirror as `isa`.
- **Dispatch:** `objc_msgSend` and its `_stret`, `_fpret` and `Super` variants live in libs32. They ask the bridge for an implementation and tail-jump to it, as the real runtime does. A guest method is entered directly. Anything else jumps to a forwarding stub, which converts the i386 arguments to the host method's types (`NSInteger`, `CGFloat` in structs, `NSRect`, out-pointers, blocks, guest varargs for `stringWithFormat:`-style methods), calls the host with `objc_msgSend` or `NSInvocation`, and converts the result back. A top-level `double` is a `CGFloat` unless the selector keyword names a time, interval, delay, date or double; `long long` likewise needs a `LongLong`-style keyword (or `fileSize`, `dataSize` and the like).
- **Guest subclasses of host classes:** every guest class gets a host *shadow class* with its name, created with `objc_allocateClassPair` under the shadow of its superclass. Its methods are trampolines into the guest implementations: a C function for integer and pointer signatures, `_objc_msgForward` plus `forwardInvocation:` for the rest. An instance is a pair: the host object (what AppKit retains and messages) and a guest block of the class's i386 `instance_size` holding the guest `isa` and ivars, which is what the guest sees as `self`. The block is created on first use and freed when the host object deallocates, so instances made by AppKit or nibs work too. The host address stops standing for the block just before the last class frees the object's memory, because another thread may get the same address for a new object at once. Outlets get setters that write the guest ivar: AppKit connects a nib outlet labelled `name` through `setName:` when the object responds to it, and otherwise writes a host ivar of that exact name, which a shadow class doesn't have. An ivar `_name` gets both `setName:` and `set_name:`, the setter AppKit asks for when the label keeps the underscore, as Interface Builder 2 nibs do.
- **Key-value observing:** shadow classes override `setObservationInfo:`, which the host's KVO calls when an instance gains or loses observers. While a guest-class instance is observed and the host has swizzled its class, a guest message whose selector that class overrides (an observed setter) goes to the host object, so the notifying setter runs and calls back into the guest implementation. A setter (a `void` method `set...:` or `_set...:` with one argument) that isn't a plain integer or pointer one gets a real IMP made by libffi, not a forwarding one: the host's KVO would report its change twice, or lose it, if the implementation it wraps forwarded. For a structure it has no setter of its own for, KVO runs that IMP as `_original_set...:`, and the IMP then runs the setter itself, as it does natively even when the program has a method of that longer name. A setter that takes a union, or a structure holding one, still forwards, since libffi cannot describe a union. A program's method takes a protocol's types only when their structures are its own in 64 bits, since today's protocols reuse names such as `setPosition:` for other structures.
- **IMPs from host classes:** `instanceMethodForSelector:` sent to a host class (or a guest class that inherits the method from one) returns a stub bound to that class, which dispatches from it as a `super` send does. Guests call such an IMP to reach the superclass's implementation from an override; a stub that dispatched on the receiver would land back in the override.
- **Sending `dealloc` directly:** on 10.6, `[self dealloc]` freed an object at once, whatever its retain count. Current Foundation retains objects around its callbacks (a notification observer for the length of its call, for example), and its release after the call would hit freed memory. So when a guest instance's `[super dealloc]` reaches the host classes outside a dealloc that a release started, the runtime drops the one reference the explicit `dealloc` stood for and frees the object, without running the guest's `dealloc` a second time, when the last host reference goes. Angry Birds sends its application delegate `dealloc` inside `applicationWillTerminate:`.
- **`lockFocus` around `drawRect:`:** 10.6 locked focus on a view by sending it `lockFocus` before `drawRect:` and `unlockFocus` after, and custom OpenGL views relied on that, overriding `lockFocus` to call `setView:` on their `NSOpenGLContext` (Apple's custom OpenGL view sample, Angry Birds). The host links a current SDK, whose layer-backed views get `drawRect:` with no `lockFocus`, so such a context never had a view and its window stayed blank. When AppKit sends `drawRect:` to a guest view whose class overrides `lockFocus`, the shadow class sends it `lockFocus` first and, if the class overrides it, `unlockFocus` after; the guest's `[super lockFocus]` and `[super unlockFocus]` inside that bracket do nothing, since AppKit has already set up drawing for the view. Headless, `-[NSOpenGLContext view]` reports the view a context was given until `clearDrawable`.
- **Views without a layer:** a program's `makeBackingLayer` may answer nil, as the window view of Unity 5 does when it draws with OpenGL. Current AppKit asks every view below one that wants a layer, the window's frame in full screen for example, and stops the program at nil, so such a view gets AppKit's usual layer.
- **Painting with `lockFocus`:** 10.6 let a program paint a view at any time between `lockFocus` and `unlockFocus`, straight into the window's one buffer, and the painting stayed until something was drawn there again. Current AppKit keeps only what `drawRect:` draws. Outside `drawRect:`, the guest's `lockFocus` now makes a context over the window's surface current (`src/bridge/window_surface.m`, which already kept drawing through a window's own graphics context), placed and clipped as the view is. The painting is shown when the program flushes, or at the next turn of the main queue. A surface nobody painted on is never shown, so a view that locks focus only to set up OpenGL is not covered. The painting goes when the program has a view there drawn again, hides or removes the view, or sets another content view. While the window is shown larger than the program made it (see below), the surface keeps the program's size, also as a QuickDraw port, and its layer is stretched, with smooth or sharp pixels as the settings say.
- **Blocks:** a block's signature gives the types of what it takes and returns. When a program hands a block to Cocoa, the host gets a block whose `invoke` is a libffi closure for that signature; it converts structures, floating point numbers, integers, objects and out-pointers and calls the program's block. In the other direction a program gets an i386 block that calls the host's, with the same conversions, a copy helper and a dispose helper. A block that goes there and back is the program's block again. A block without a signature, as compilers before 10.6 made them, gets up to six plain words. `tests/guest/objc_block_types.m` covers these.
- **Messages passed on:** when neither the guest nor the host class has a method, the object is asked for `forwardingTargetForSelector:`. The program then goes on in that object's method with the same arguments. Without such an object, `methodSignatureForSelector:` and `forwardInvocation:` get their turn. `tests/guest/objc_forward_target.m` covers it.
- **Identity:** `handle_for`/`handle_host` ask the bridge first, so every bridge maps a guest-class instance to its host object and back, and host classes to their mirrors.
- **Exceptions:** guest `@try`/`@throw` stay in guest code (libs32). A host exception raised inside a forwarded call is caught by the forwarder, which returns into `objc_exception_throw` with it. A throw whose handler lies beyond a host frame is reported through `s32_objc_escape`, the hook a backend unwinder will plug into; for now the host frames are abandoned.
- **Headless:** with `S32_HEADLESS=1` window ordering, full screen, activation, modal panels and cursor changes are no-ops and the app's activation policy is Prohibited. `toggleFullScreen:` posts the will and did notifications and reports `NSWindowStyleMaskFullScreen` in `styleMask` until the window leaves full screen, without resizing it.
- **View full-screen mode:** a window whose content view the guest takes full screen (`enterFullScreenMode:withOptions:`) keeps answering that view to the guest's `contentView` until the view exits, as 10.6 did; current AppKit moves the view to its own window, so games that ask `[[window contentView] isInFullScreenMode]` saw windowed mode. On exit the view goes back into its window. Headless runs leave the display alone but report the mode as entered.
- **Cocoa windows in a switched mode:** a window whose content fills the screen of the mode the program switched to is shown over that mode's picture (`cocoa_display.m`). The program goes on seeing the frame it set, the mode's size as the screen, and mouse positions in the mode's points; its methods and notifications do not hear of the size on the real screen (`s32_mode_hides`). Block observers do. `-[NSOpenGLContext setFullScreen]` uses the same full screen window as CGL and AGL. On a real Mac there is none: mouse events of a full screen context therefore come to the program without a window, at a point of the screen, and keys go on to the window that had the keyboard before.
- **Making room for other programs:** when another program comes to the front, a Cocoa window above the normal level that fills the screen of the switched mode goes behind the other windows, and gets its level back when the program is in front again, unless the program has set one in the meantime (`step_aside` in `objc_foundation.m`). So does any full screen window of a game that turned app switching off.
- **A content view that leaves its window:** current AppKit forgets the content view when it is taken out of the frame view. 10.7.5 keeps it, wherever it is, and keeps resizing it with the window until another one is set. Guest windows do the same (`install_window_frames` in `objc_foundation.m`); Firefox moves its content view below the title bar's buttons this way. A guest view placed below everything in a frame view goes just above current AppKit's own backdrop, which would hide it (`tests/guest/nswindow_content_moved.m`).
- **Carbon window refs:** `-[NSWindow windowRef]` gives a Cocoa window a `WindowRef` whose `GetWindowPort` port AGL can draw into (`aglSetDrawable`), as Unity 4.3 and earlier do; it lives as long as the window. For QuickDraw the port has the pixels of the window's surface (`src/bridge/window_surface.m`), made at the first call that needs them, with 0,0 at the top left of the content; drawing shows at `QDFlushPortBuffer` or the next turn of the main queue, and goes when a view there draws again. While OpenGL draws in the window, QuickDraw's drawing stays hidden, as it lay under OpenGL's surface. Other Carbon window calls do not accept it.
