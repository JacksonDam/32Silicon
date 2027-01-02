# libSystem bridges

This page covers the libSystem functions that the host still exports and that 32Silicon used to leave unbridged: Grand Central Dispatch, the `long double` math library, and the remaining C library, POSIX, BSD and Mach calls. Each section gives the conversions, the rules for emulated objects, and the calls that are documented failures.

## Grand Central Dispatch (`src/bridge/dispatch.c`)

### Objects

Guest dispatch objects are the host's own libdispatch objects.

- **Handles.** The guest holds a handle (`handle_for_opaque`) for each host queue, group, semaphore or source. The same host object always gives the same handle, so `dispatch_get_current_queue() == queue` and `dispatch_get_global_queue(0, 0) == dispatch_get_global_queue(0, 0)` hold, as they do on 10.6.
- **The main queue.** In 10.6, `dispatch_get_main_queue()` is a macro for `&_dispatch_main_q`, so the guest sees a guest data symbol (`__dispatch_main_q`, 128 bytes, never read). That address and the host main queue are mapped to each other in both directions.
- **Source types.** `DISPATCH_SOURCE_TYPE_*` are addresses of guest data symbols (`__dispatch_source_type_timer` and the rest), each mapped to the host's type. An unknown type address makes `dispatch_source_create` return NULL. The 10.7 `__dispatch_queue_attr_concurrent` is mapped the same way, so a guest built with a later SDK can create concurrent queues. Any other attribute gives a serial queue, as 10.6 required NULL.
- **Records.** Each host object the guest has seen has a host-side record. It holds the guest context, the guest finalizer, the guest label copy and the source handlers.
  - An object the guest created has the record as its *host* context and a host finalizer.
  - When the last reference goes, the host finalizer runs the guest finalizer with the guest context, on the object's target queue as libdispatch does. It then releases the copied handler blocks, drops the handle and frees the record.
  - libdispatch frees an object *before* its asynchronous finalizer runs, so a new object can take the same address while the old record is still registered. A newly created object therefore always gets a fresh record. It takes over the stale record's handle, which maps that host address anyway, and the stale record is orphaned: its finalizer still runs the guest finalizer, but it no longer drops the handle or unlinks anything.
  - Global queues and the main queue are never finalized, so their records live for the whole run.
- **Labels.** `dispatch_queue_get_label` returns a guest copy of the host label, made once per queue. Global queues therefore report the host's labels, such as `com.apple.root.default-qos`, rather than 10.6's `com.apple.root.default-priority`.
- **Times.** `dispatch_time_t` values pass through unchanged. `DISPATCH_TIME_NOW` (0) and `DISPATCH_TIME_FOREVER` (~0) are the same on both sides. Every other value comes from the guest calling `dispatch_time` or `dispatch_walltime`, so it is already in the host's encoding. This matches the runtime's `mach_absolute_time`, which also reports raw host ticks with the host's timebase. A guest that adds nanoseconds to a `dispatch_time_t` by hand is as wrong here as on any machine whose timebase is not 1/1.
- **Data.** `dispatch_source_get_data`, `get_mask` and `get_handle` truncate the host's 64-bit `unsigned long` and `uintptr_t` to the guest's 32 bits. Sources report 32-bit values on i386, too.

### Blocks

Guest blocks follow the i386 Blocks ABI: `isa`, `flags`, `reserved`, `invoke` and `descriptor`, each 4 bytes, with `invoke` at offset 12. The guest's blocks runtime (`_Block_copy`, `_Block_release`, `_Block_object_assign`, `_Block_object_dispose` and the `_NSConcreteStackBlock` family) already exists: `runtime/libs32/blocks.c` exports it from `libs32.dylib`, which the loader binds ahead of the bridges. GCD uses it as follows.

- **Asynchronous submissions** (`dispatch_async`, `dispatch_after`, `dispatch_group_async`, `dispatch_group_notify`, the barrier variants and source handlers) copy the block with the guest's own `_Block_copy`, run through `cpu_call` on the submitting thread. They release it with `_Block_release` after the last use. A stack block therefore survives its frame, and `__block` variables are moved to the heap exactly as the guest's runtime does it.
- **Synchronous calls** (`dispatch_sync`, `dispatch_apply`, `dispatch_once`) call the block in place without copying, as libdispatch does.
- **Invocation** is `cpu_call(invoke, {block, arguments...})`; `dispatch_apply` passes the 32-bit index as the second word.
- **Without `libs32.dylib`**, for example when `S32_GUEST_LIBRARIES` names a folder without it, blocks are used uncopied, after one warning.

### Threading model

Work runs on host libdispatch threads, and each one becomes a guest thread the first time it runs guest code.

- **Queues.** Guest work is submitted to the host queue as a host function (`dispatch_async_f` and the other `_f` entry points) that carries a small host record holding the guest function and context, or the copied block. libdispatch picks the thread as usual: the main thread for the main queue, and its worker pool for everything else.
- **Guest stacks.** The trampoline calls `gthread_attach_sized(512 KB)` before the first `cpu_call` on a thread with no guest state. That gives the thread a guest stack, a TSD block, a `%gs` base and a guest `errno`. 512 KB is the stack size of 10.6's dispatch worker threads. Without this step `cpu_call` would still work, but would give every worker a main-thread-sized 8 MB stack.
- **Thread exit.** When libdispatch retires a worker, the runtime's thread-key destructor frees its guest stack, TSD and backend state. Guest `pthread_key_create` destructors do not run for these threads: the runtime does not run them for host threads it attached implicitly. On 10.6 they did run when a worker thread exited.
- **Nesting.** A guest block can call back into dispatch (`dispatch_sync` from inside `dispatch_async`, and so on). The host call then nests inside the guest call on the same thread, which `cpu_call` supports. Deadlocks are the same as on 10.6, for example `dispatch_sync` to the current serial queue.
- **The main queue and `dispatch_main`.** Main-queue work runs when the host main thread drains it: in `CFRunLoopRun`, `-[NSApplication run]`, `RunApplicationEventLoop` or any other host run loop that the guest's bridged event loop runs. `dispatch_main` is the host's: it exits the main thread, and libdispatch then drains the main queue on a worker thread, which becomes a guest thread as above. The program's work goes straight into the host's main queue, so its order against sources, operations and suspended queues is the host's. Feral's games run their whole main loop inside a `dispatch_sync` to the main queue; the host does nothing else from that queue until the loop ends, as on 10.6. The runtime's part of the work for the main thread (windows, contexts and the pointer, asked for by other threads) must not wait that long: `s32_main_later` and `s32_main_turn` in `main_jobs.c` put it into the host's main queue, and while the main thread is inside work from that queue also into the run loop, which does it as soon as the program runs one in there. Work for the main thread anywhere in the runtime uses these two and never `dispatch_get_main_queue` directly.
- **`dispatch_once`** runs on guest memory, not on a host `dispatch_once_t`, because the 10.6 header's inline fast path reads the predicate directly. The predicate is 0 at first. While the function runs it holds the running thread's guest `pthread_self`, and afterwards ~0 (`~0l`, which the macro tests). Other callers wait on one host condition variable. The function is called outside the lock, so nested `dispatch_once` on different predicates works.

### Added beyond the list

What came after 10.6 is there too:

- the barrier calls (10.7), queue-specific data, and `dispatch_async_and_wait`;
- data objects, whose bytes are copied into guest memory when a program maps or applies them and they are not there already, and `dispatch_read`, `dispatch_write` and `dispatch_io` channels;
- work items (`dispatch_block_create` and its family), which are blocks of the program with a host work item behind them;
- quality-of-service, inactive and autorelease attributes, workloops, `dispatch_activate` and the queue assertions.

### Tests

`tests/guest/gcd_dispatch.c` covers the following. Its expected output comes from the same program built natively for the host.
- serial ordering, labels, the current queue and global queue identity;
- groups with waits, timeouts, enter and leave;
- `dispatch_apply` and `dispatch_apply_f`;
- semaphores, `dispatch_after` and `dispatch_after_f`, `dispatch_once` and `dispatch_once_f`;
- contexts and finalizers, suspend and resume;
- timer, data-add, data-or (with the `_f` handler and the context) and read sources;
- wall time, and the main queue under `dispatch_main`.

`tests/guest/gcd_newer.c` covers what came later.

## `long double` and the floating-point environment (`src/bridge/longdouble.c`)

### The guest format

On i386 Darwin, `long double` is the x87 80-bit extended format: a 64-bit significand with an explicit integer bit, a 15-bit exponent and a sign. It is stored in **16 bytes** with 16-byte alignment (`sizeof` is 16; the last 6 bytes are padding). As an argument it takes 16 bytes, four stack words, aligned only to 4. It is returned in `st(0)`.

- The C library's `long double` functions read their arguments as 10 bytes at the argument's first word, so `powl(x, y)` reads `x` at word 0 and `y` at word 4.
- Results written through pointers (`modfl`) store 10 bytes and leave the padding alone.
- Integer arguments and out-pointers after a `long double` come at the next word: `ldexpl`'s `int` is at word 4, and `remquol`'s `int *` is at word 8.

### Precision rule

- **arm64 hosts.** The host has no extended type; its `long double` is `double`. Arguments are converted to the nearest `double` with `f80_to_double` (the interpreter's own conversion, round to nearest even, overflowing to infinity, with subnormals kept where `double` has them). The host's `double` function runs, and the result returns in `st(0)` exactly (every `double` is an 80-bit value). Results carry 53 bits, not 64.
- **x86_64 hosts.** On Intel Macs and Rosetta, the host's `long double` is the same 80-bit format. Arguments are copied bit for bit, the host's real `*l` functions run, and the result goes back through `st(0)` unrounded. `struct gcall` gained `fpx`, a 10-byte result that a bridge selects with `fp = 2`. compat32 loads it with `fldt`; the interpreter, whose x87 registers are doubles, takes `fpv`, which is always set as well.
- **The interpreter's x87 is double.** Even on x86_64, a value computed in the interpreter has at most 53 bits before it reaches a bridge. Only values the guest copies from memory without passing them through the FPU arrive at full precision. The architecture page already lists this as a known difference.
- **Exact comparisons.** `nexttoward`, `nexttowardf`, `nexttowardl` and `nextafterl` decide their direction by comparing the raw 80-bit values exactly, not after rounding, so `nexttoward(1.0, 1.0L + 2^-60)` moves up even on arm64 when that argument reaches the bridge intact.
- **The next value.** On arm64, and with the interpreter on x86_64, `nexttowardl` and `nextafterl` return the next `double`, not the next 80-bit value, because the next 80-bit value would round back to the argument in `st(0)`. They return the nearest value in that direction that the runtime can represent.
- **Integer results.** `lrintl` and `lroundl` return the i386 `long`, 32 bits. Out of range or NaN gives 0x80000000, the x87 "integer indefinite" that `fistp` stores on real hardware. `llrintl` and `llroundl` saturate the same way at 0x8000000000000000. The host's 64-bit `long` would saturate differently; the expected test output was edited for that one line, citing Intel's documentation of `FIST`/`FISTP`.
- **Rounding modes.** `rintl`, `nearbyintl`, `lrintl` and `llrintl` follow the guest's x87 rounding control, read from the guest CPU (see below), and not the host's rounding mode. The interpreter has no hardware rounding state for the host to inherit.
- **`signgam`.** `lgammal` copies the host's `signgam` into the guest's `_signgam` (a new 4-byte data symbol). The existing `double` `lgamma` bridge does not update it yet.
- **`math_errhandling`.** `__math_errhandling` forwards the host's value (2, `MATH_ERREXCEPT`).

### The floating-point environment

The 10.6 i386 `fenv_t` is `{uint16_t control, uint16_t status, uint32_t mxcsr, char reserved[8]}`: direct copies of the x87 control and status words and of the SSE `MXCSR`. `fexcept_t` is a 16-bit flag set. The `fe*` functions act on the *guest's* FPU, so a new backend hook reads and writes it: `cpu_fpu_get` and `cpu_fpu_set`.

- **Interpreter.** The hook reads and writes the calling thread's `struct icpu`: the x87 control word, the exception bits of its status word (TOP is merged in on read) and `mxcsr`.
- **compat32.** It uses `fnstenv` and `fldenv` with `stmxcsr` and `ldmxcsr` on the host thread. That thread's FPU *is* the guest's FPU. The error-summary and busy bits are not set when flags are written, so a flag raised for an unmasked exception does not trap on the next x87 instruction.
- **Flags.** Exceptions read as the OR of the x87 and SSE flags, as the header specifies. `feclearexcept` clears both. `feraiseexcept` and `fesetexceptflag` set the SSE flags, which is where Apple's implementation raises them, by SSE arithmetic. They do not trap. `FE_ALL_EXCEPT` is 0x3d: the denormal flag is excluded, as in the header.
- **Rounding.** `fesetround` sets both the x87 RC field and the `MXCSR` RC field, and rejects any value other than the four modes with a nonzero result.
- **`feholdexcept`** saves the environment, clears the flags and masks every exception in both units. **`feupdateenv`** installs an environment and then raises the flags that were set before.
- **Default environments.** `_FE_DFL_ENV` and `_FE_DFL_DISABLE_SSE_DENORMS_ENV` are guest data symbols holding the defaults: control 0x037f, status 0, `MXCSR` 0x1f80, plus FZ and DAZ (0x8040) for the second. Passing either one, by address, installs those values even if the guest has changed the copy.
- **What the interpreter records.** The interpreter honours the rounding control in x87 arithmetic and keeps the x87 invalid and divide-by-zero flags. It does not record the inexact, overflow and underflow flags of ordinary arithmetic, so `fetestexcept` after a computation reports less than real hardware would. Flags the guest sets through `fenv` read back exactly.

### Tests

`tests/guest/longdouble_math.c` calls every function through a volatile function pointer, so clang cannot fold the call or replace it with an x87 instruction. It also covers the rounding modes, the environment calls and `wcstold`. The expected output is the program built natively for arm64, except `lrintl(1e20L)` (see above). The x86_64 native build prints the same. The test uses `log1pl(1.5L)`, because Rosetta's x87 gives `log1pl(1e-10L)` as 1.00000000029e-10, wrong in the ninth digit. That would make the compat32 run disagree with an Intel Mac.

## ICU (`src/bridge/icu.c`)

The 14 functions RegexKitLite imports from `libicucore`: 12 of `uregex_*`, `u_errorName` and `u_strlen`. They go to the host's `libicucore`. A `URegularExpression` is an opaque handle. ICU reads the text given to `uregex_setText` in place, so it stays in guest memory, which the guest must keep as it would on a Mac. `uregex_appendReplacement` and `uregex_appendTail` move the guest's 32-bit buffer pointer on. The converters (`ucnv_*`) that turn text between Unicode and older character sets go to the host too, because eON, the layer under DiRT Showdown, converts all its text with them. ICU's own callbacks for characters it can't convert are passed on; a program's own callback isn't called, and the characters are replaced instead. `u_init`, `u_cleanup`, `u_tolower` and `u_toupper` are bridged as well, and the rest of ICU is not. The tests are `tests/guest/icu_regex.c` and `icu_convert.c`, whose expected output is the program built natively for arm64.

## zlib (`src/bridge/zlib.c`)

The guest's zlib is 1.2.3, the version 10.6 shipped: `uLong`, `uInt`, pointers and `z_off_t` (a `long`) are all 32 bits. The host's zlib is newer, and its `uLong` and `z_off_t` are 64 bits. Streams keep the existing model: the guest's 56-byte `z_stream` holds a handle to a host record with a host `z_stream`, synchronised before and after every call.

- **`deflateCopy` and `inflateCopy`** copy the guest structure and give the copy its own host record and stream.
- **`deflateSetHeader` and `inflateGetHeader`** convert the guest's 52-byte `gz_header` to a host one kept in the record. The `extra`, `name` and `comment` pointers point into guest memory. zlib keeps the header pointer for the life of the stream, so the scalar results (`text`, `time`, `xflags`, `os`, `extra_len`, `hcrc`, `done`) are copied back into the guest's header after every `inflate`. A deflate header is read once, when the gzip header is written.
- **`inflateBack`** gets host trampolines for the guest's `in` and `out` functions. `in` receives a guest cell for its buffer pointer, which is converted on return. `out` receives the window address (the window is guest memory, given to `inflateBackInit_`), or a guest copy when zlib hands out any other buffer.
- **`gzFile`** is an opaque handle to the host's `gzFile`. `gzprintf` formats with the runtime's guest-varargs formatter, then writes the text. `gzseek` and `gztell` return the 32-bit `z_off_t`, and -1 past 2 GB. `gzerror` returns a per-thread guest copy of the message.
- **`get_crc_table`** returns a guest copy of the table as 256 32-bit entries; the host's entries are 64-bit `z_crc_t`.
- **`zlibCompileFlags`** keeps the host's flags but reports the guest's type sizes in the low byte: 32-bit `uInt`, `uLong`, `voidpf` and `z_off_t`, that is 0x55, per `zlib.h`'s description of those bits. That is the one line of `tests/guest/zlib_more.expected` that differs from the native host run.
- **`adler32_combine` and `crc32_combine`** widen the 32-bit length.

- **Later functions** (`inflateReset2`, `deflateGetDictionary`, `gzbuffer`, `gzfread` and others) are in `tests/guest/zlib_newer.c`.

## Signals (`src/bridge/signals.c`)

Before this work the runtime recorded guest handlers but never installed host handlers. A guest handler therefore ran only for `raise` and `kill` on the process itself, and an `alarm`, a `SIGPIPE` the guest wanted to catch, or a signal from another process got the host's default action. Signals are now delivered to guest handlers on the guest CPU.

### Dispositions

- The guest's `sigaction` table (handler, mask, flags, with i386 values identical to the host's) lives in the bridge.
- For an **asynchronous signal** with a guest handler, the bridge installs a host handler, `host_catch`, with `SA_SIGINFO` and the guest's `SA_RESTART`, `SA_NOCLDSTOP` and `SA_NOCLDWAIT`. The asynchronous signals are every signal except the synchronous faults the backends own (`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`, `SIGTRAP`), `SIGABRT`, `SIGKILL` and `SIGSTOP`.
- `SIG_IGN` and `SIG_DFL` are installed on the host as they are.
- **Exception:** `SIG_DFL` on a signal that the launch record owns (`SIGTERM`, `SIGINT` and `SIGHUP` under `S32_RECORD`) restores the record's handler instead.
- Guest handlers for the fault signals and `SIGABRT` are only recorded in the table. The host does not know them, so when the program raises one that is blocked, the bridge keeps it until the program unblocks it.

### Delivery

`host_catch` is async-signal-safe. It finds the receiving thread's `struct gthread` with `pthread_getspecific`, saves the `siginfo` fields, sets a bit in the thread's `sig_pending`, and writes a 16-byte record to a pipe that the runtime's signal thread reads. The guest handler then runs in one of these ways:

1. **At the next bridge return on that thread (interpreter).** `import_call` tests `sig_pending` after every bridge call. If a deliverable signal is pending, `s32_signal_inject` builds a signal frame on the guest stack: a saved area with `eip`, `eax`, `edx`, `esp` and the old mask; an i386 `siginfo_t` (64 bytes) and `ucontext_t` (32 bytes); and an `mcontext` (600 bytes) whose thread state holds the guest registers. It then enters the handler as if called from a return stub. When the handler returns into the `_s32_sigreturn` stub, the stub restores the mask and the saved registers and resumes at the interrupted return address. The handler runs on the interrupted thread as an ordinary top-level guest call, so `siglongjmp` out of it works and no host frames are abandoned. Only caller-saved state is replaced, as a call to the bridge already did; an x87 result the bridge returned stays in `st(0)` across the handler.
2. **Nested, at the next bridge return (compat32).** compat32 cannot redirect the guest's return, so `s32_c32_dispatch` runs the handler with `cpu_call` before returning to 32-bit code.
3. **At once, for a handler on the thread's alternate stack** (`SA_ONSTACK` after `sigaltstack`). Wine finds a thread's data by that stack, so such a handler never runs on another thread. A thread stopped in its translated code leaves that at the next block, and one in 32-bit code (compat32) is redirected there. A thread in a host function runs the handler inside the host's signal handler, but only in a system call that waits for something (`waits` in `signals.c`: `read`, `poll`, `psynch_cvwait`, `mach_msg` and so on) and while it neither has nor waits for a lock of the runtime (`s32_lock` and the lock of the page table count in `gthread.sig_held`). Anywhere else the runtime may be halfway through something the handler needs, such as `mmap`. Until the handler has run, the signal thread sends the thread `SIGEMT` after 2 ms, then at up to 32 ms intervals, to try again.
4. **On the signal thread, after 50 ms,** for all other handlers. A thread that runs guest code without calling a bridge, such as `while (!flag) {}`, would never reach a delivery point. The signal thread therefore claims a pending signal that is still unclaimed after 50 ms and runs the handler itself. Claims are atomic, so a handler runs exactly once. The handler runs with the mask it would have on the interrupted thread: that thread's mask, its `sa_mask` and its signal. So a signal that every thread blocks stays pending. When the handler returns, its signal is open again, so one that it raised again arrives.
5. **Re-routed.** A signal that lands on a host thread that is not running guest code (an AppKit, audio or libdispatch thread) is redirected with `pthread_kill` to a guest thread. In order of preference, that is a thread in `sigwait` for it, a thread in `sigsuspend` or `pause` that does not mask it, the main thread if it does not mask it, or any guest thread that does not mask it. If every active guest thread masks it, it is held as process-pending and goes to the first thread that unblocks it, suspends for it or waits for it. With no active guest thread it runs on the signal thread. A signal re-routed four times without being delivered runs on the signal thread, so a thread that keeps leaving guest code cannot cause a loop.

Signals can come faster than their handlers run, which under Rosetta left the program no time at all. After 16 handlers in a row that ended with the next signal waiting, the thread goes on with its work for 1 ms (`gthread.sig_crowd`, `sig_rest`). `raise`, a changed mask and `sigsuspend` do not wait for that. A `pthread_kill` for a signal that already waits for a handler on the alternate stack is done, because one waiting signal stands for all of the same number.

When a thread ends, the signals waiting for it run on it first. From then on no signal reaches it, as on macOS, except those of faults (`SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL`, `SIGTRAP`): macOS still empties the thread's autorelease pool, which runs code of the program, and a thread that blocks the signal of a fault repeats the instruction forever. The runtime's signal thread leaves them open for the same reason. `tests/guest/thread_end_faults.m` covers it.

When a signal and a fault come at the same moment, macOS enters both handlers before either runs, and reports the fault at the first instruction of its signal entry instead of the program's instruction. The fault handlers return from there (`s32_signal_entry`), the signal's handler runs, and the instruction faults again with the right address.

A program may leave a handler with `siglongjmp` every time, and each jump leaves the handler's run and the host functions below it on the host stack. `longjmp` therefore calls `_s32_long_jump`. Once a jump would leave 16 runs behind, that goes on in the run the target belongs to, which gives the stack back.

### Masks

Each guest thread's mask is its host thread's mask, as before (`sigprocmask` and `pthread_sigmask` forward). It is mirrored in `gthread.sig_mask` for routing. The kernel therefore holds a masked signal pending exactly as on 10.6, and unblocking it delivers it before `sigprocmask` returns. During a handler the mask is the old mask plus `sa_mask` plus the signal, unless `SA_NODEFER` is set; `SA_RESETHAND` resets the disposition first.

### Calls

- **`raise`, `kill(getpid())` and `pthread_kill(pthread_self())`** deliver to the calling thread, with `si_pid` set. `kill` on the process becomes a real process-directed `kill` when the caller masks the signal or another thread is in `sigwait` for it, so `sigwait` receives it.
- **`pause`, `sigsuspend` and both `sigpause`s** (BSD `_sigpause` takes a mask; XSI `_sigpause$UNIX2003` takes a signal number and is registered separately) block every signal, check for process-pending signals, then call the host `sigsuspend`. That closes the lost-wakeup window. A signal that woke the call is delivered at the bridge return even though the restored mask blocks it again, and the call returns -1 with `EINTR` after its handler, as POSIX requires.
- **`sigwait`** registers the thread as a waiter and installs `host_catch` for each signal in the set while it waits, even if the guest has no handler. A signal arriving on any other host thread is then forwarded to the waiter instead of taking its default action.
- **`sigpending`** reports the host's pending set plus the thread's undelivered and the process-pending signals.
- **BSD and XSI wrappers.** `signal` and `bsd_signal` (BSD semantics: `SA_RESTART` unless `siginterrupt` turned it off), `sigvec` (`SV_INTERRUPT` is the inverse of `SA_RESTART`), `sigblock`, `sigsetmask`, `sighold`, `sigrelse`, `sigignore` and `sigset` (with `SIG_HOLD`, 5) are built on the same table and masks.
- **`sigaltstack`** records and returns the guest's alternate stack per thread, and checks `MINSIGSTKSZ` (32 KB). Handlers with `SA_ONSTACK` run on it, with a context that has all registers of the interrupted code; changes to it take effect when the handler returns.
- **`psignal` and `strsignal`** forward. `strsignal` returns a per-thread guest copy; the host's text is "Interrupt: 2", where 10.6 said "Interrupt".
- **`fork`.** `pthread_atfork` resets the child: a new pipe, a new signal thread if any host handler is installed, and a registry holding only the forking thread. Before it, `src/fork_locks.c` takes the runtime's locks, so that no other thread is halfway through a change, and the child gets them all free. It waits up to 250 ms for that. The program's code runs under three of the locks, and it can take any time: a `pthread_once` function, the initializers of a library that is being opened, and exit handlers. While another thread is in such code (`s32_lock_for_program`), the fork goes on without that lock. The child then has it free too, and a `pthread_once` that was under way starts again there. `tests/guest/fork_beside_program_code.c` covers it.

### Known differences

- **Thread choice.** A process-directed signal may still be handled by a guest thread that masks it, when the kernel picks a runtime thread that does not mask it, and no guest thread is free, so the signal is held. Programs that mask a signal everywhere before using `sigwait` behave as on 10.6.
- **The 50 ms fallback** runs the handler on another thread. A handler that `siglongjmp`s while the thread it interrupted is in a pure compute loop cannot work, because the jump buffer belongs to the other thread. On 10.6 it would. A signal that the interrupted thread blocks and that the handler sends with `raise` stays with the signal thread, where the program does not find it; sent with `kill`, it arrives.
- **`SIGEMT`** is also the runtime's. The host handler for it stays when the program sets the signal to its default or ignores it, and does then what the program asked for. A `SIGEMT` that the runtime sent is known by `gthread.sig_again`.
- **Debug switch.** `S32_BACKTRACE_AFTER` uses `SIGINFO` for the interpreter's sampler, so a guest `SIGINFO` handler conflicts with that debugging switch only.
- **Launch records.** Under `S32_RECORD`, the launch record owns `SIGTERM`, `SIGINT` and `SIGHUP`. Before a guest handler for one of them runs, the record is marked as ended by that signal and written. That is the first exit reason it sees, and it keeps it. A game whose SDL quit handler turns the harness's `SIGTERM` into a normal exit is therefore still recorded as stopped by the signal, as it was when guest handlers never ran. Without a guest handler, the record's own handler still runs as before.

## Processes and timers (`src/bridge/process.c`)

- **Helper programs.** `posix_spawn`, `posix_spawnp` and the `exec` family share the same executable selection. Scripts and native programs go to macOS. A thin i386 executable or a universal binary with only i386 and PowerPC slices runs under the parent's CPU backend. A universal binary with a 64-bit Intel or arm64 slice goes to macOS by default. A spawn attribute can request the i386 slice explicitly. The runtime checks execute permission and passes the actual executable path separately from the caller's `argv[0]`. Its child entry bypasses the app launcher, so even a runtime installed in a script-based app loads the helper.
- **Spawn.** Each guest file-action or attribute object holds a 32-bit opaque handle. macOS applies the ordered open, close, dup2 and inherit actions, process group, signal mask, default signals and flags. Binary preferences apply to the requested program alone. The PID is written on success and errors are returned directly. The Mach port attribute extensions are unimplemented.
- **Disk images.** `hdiutil attach` in a command for `system` or `popen` gets `-nobrowse`: the window that opens in the Finder would take the front from a game that attaches its data as it starts. The volume is mounted as usual, only the Finder does not show it. A command with `-autoopen` or `-nobrowse` stays as it is. If the command names a mount point, the log says which disk is there afterwards and the names of its first 16 items, or why it can't be read, what up to two property lists among them say, and whether the answer that the command wrote to a file names that folder. The disks are listed again when the program shows a message.
- **Search.** `posix_spawnp`, `execvp` and `execlp` use the parent's `PATH`, defaulting to `/usr/bin:/bin`. `execvP` takes its own search path. Empty components name the current directory. A slash bypasses search. These calls try `/bin/sh` on `ENOEXEC` and remember a permission error if no later candidate runs.
- **Environment.** `environ` and `_NSGetEnviron()` share one guest pointer, updated by `setenv`, `unsetenv` and `putenv`. When an i386 helper receives a custom or empty environment, the runtime supplies missing settings from the parent. These are `S32_GUEST_LIBRARIES`, `S32_OS_VERSION`, `S32_SDK_VERSION`, `S32_GPU_VENDOR`, `S32_HOST_TIMEBASE`, `S32_JIT`, `S32_MGL`, `S32_GAME_FIXES`, `S32_HEADLESS`, `S32_MUTE`, `S32_NO_NETWORK`, `S32_NO_IPC`, `S32_STEAM_REMOTE_DIR`, `S32_CAPTURE_TEST_DEVICES` and `S32_NO_LOG_FILE`. Explicit values win. Native tools receive the supplied environment unchanged.
- **`vfork`** is `fork`, which POSIX allows: the child gets a copy of guest memory instead of sharing it. **`daemon`** is the host's.
- **Waits.** `wait3`, `wait4` and `waitid` convert `struct rusage` (i386 `timeval`s and 32-bit `long`s) and `siginfo_t`. `pselect` converts its `timespec` and passes the guest's `fd_set`s directly: they are 32 32-bit words on both sides.
- **Timers.** `alarm`, `ualarm`, `setitimer` and `getitimer` forward. `itimerval` is converted: i386 `timeval` is 8 bytes. The resulting `SIGALRM`, `SIGVTALRM` and `SIGPROF` arrive through the signal delivery above.
- **Documented failures:** `settimeofday` and `adjtime` with a delta set the system clock. They return -1 with `EPERM` and never reach the host. `adjtime(NULL, &old)` is a query and forwards; the host answers `EPERM` to that too for a user without privileges.

`tests/guest/spawn.c` checks the [Darwin spawn interface](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man2/posix_spawn.2.html) with the 10.6 SDK. After building the guests and the app, run `python3 tests/spawn_bundles.py` to export two temporary apps. The first repeats the process tests from an app bundle. The second starts through a shell script and alternates between the native and i386 slices of a helper using [binary preferences](https://developer.apple.com/library/archive/documentation/System/Conceptual/ManPages_iPhoneOS/man3/posix_spawnattr_setbinpref_np.3.html).

## Threads (`src/bridge/pthread.c`)

- **Attributes.** The guest's 40-byte `pthread_attr_t` stores every attribute:
  - the guard size, rounded to the 4 KB guest page; the default is one page, as on 10.6, where the arm64 host says 16 KB;
  - the stack address, kept as the stack's *top* as Darwin's `setstackaddr` expects, so `getstack` returns `top - size`;
  - the inherit flag, the policy, the priority (31 by default) and the scope. `PTHREAD_SCOPE_PROCESS` is `ENOTSUP`, as on Darwin.
  - `pthread_create` still allocates its own guest stack of the requested size. A caller-supplied stack address is recorded but not used.
- **Other attribute objects.** Mutex attributes store protocol, process-shared and priority ceiling; condition and read-write lock attributes store process-shared.
- **Forwarded or answered here.** `pthread_mutex_getprioceiling` and `setprioceiling` forward on the host mutex. `pthread_getname_np`, `pthread_cond_signal_thread_np` and `pthread_from_mach_thread_np` find the host thread through the signal registry, which knows every guest thread, including the main thread and attached threads. `pthread_is_threaded_np` and `pthread_yield_np` forward. `pthread_getconcurrency` and `setconcurrency` keep the hint.
- **Quality of service** and the mutex policy functions of later systems forward; a class set in the attributes is applied when the thread is created.
- **`pthread_atfork`** keeps up to 64 guest handler triples. One host `pthread_atfork` runs them on the forking thread: the prepare handlers in reverse order, then the parent or child handlers in order.
- **Per-thread credentials.** `pthread_setugid_np` is a **documented failure** (per-thread credentials need privileges): it returns -1 with `EPERM`. `pthread_getugid_np` answers as the host does for a thread without assumed credentials, -1 with `ESRCH`, since no guest thread can have them. The modern SDK no longer declares the call, so it is not forwarded.

### Tests

`tests/guest/signal_alternate.c`, `signal_crowd.c` and `raise_blocked.c` cover handlers on the alternate stack, signals close together in threads that map memory and wait, and blocked signals of every kind.

`tests/guest/signals_process.c` covers the following. Its expected output is the same program built natively for arm64. The only change is the guard size line, which shows the 4 KB guest page instead of the host's 16 KB.
- the signal handlers: `SA_SIGINFO`, `siglongjmp` from a handler, and blocked and pending signals;
- `pause`, `sigsuspend` and a pure compute loop, each interrupted by `setitimer`;
- `sigwait` fed from another thread, and `pthread_kill` to the caller and to another thread;
- `SA_RESETHAND`, the BSD and XSI wrappers, `sigaltstack` and `strsignal`;
- the thread attributes;
- `fork` with `pthread_atfork`, and `wait4`, `waitid` and `wait3`;
- `vfork` and `execv` of the test itself, which re-enters 32Silicon; `execl` and `execvp` of `/bin/sh`; and failed `exec`s.

## Mach (`src/bridge/mach_more.c`)

Port names are host port names, as everywhere else in the runtime, so calls that only pass ports, integers and integer arrays forward directly. That covers `host_request_notification`, the special and exception ports, the policies, `task_suspend` and the rest. MIG's in-line structures are arrays of `natural_t` and `integer_t`, identical on i386 and on the host, and are passed through guest memory. The conversions are below.

### Conversions

- **Out-of-line arrays** (`mach_port_names`, `mach_port_get_set_status`, `mach_port_space_info`, `mach_ports_lookup`, `host_processor_info`, `host_processor_sets`, `host_processors`, `host_lockgroup_info`, `host_virtual_physical_table_info`, `processor_set_tasks`, `processor_set_threads`, `task_get_emulation_vector`). The host allocates the array in its own address space, above 4 GB. It is copied into a fresh guest mapping, which the guest's `vm_deallocate` frees, and the host copy is deallocated. Every element type involved (ports, `integer_t`, `hash_info_bucket_t`, `ipc_info_name_t`, `lockgroup_info_t`) has the same layout on both sides.
- **The task port.** Calls that act on memory or names in a task accept only `mach_task_self()`. Another task gives `KERN_INVALID_ARGUMENT`, and a null port gives `MACH_SEND_INVALID_DEST`. The runtime cannot translate another task's addresses.
- **Virtual memory on guest addresses.** `vm_read`, `vm_read_list`, `vm_read_overwrite`, `vm_write` and `vm_copy` work on the guest window, checking the guest page table. An unmapped range gives `KERN_INVALID_ADDRESS`, and a page without the needed access gives `KERN_PROTECTION_FAILURE`. `vm_read` returns a new guest mapping.
- **Host page alignment.** `vm_inherit`, `vm_behavior_set`, `vm_msync`, `vm_machine_attribute`, `vm_wire` and `mach_vm_wire` apply to the host pages covering the guest range. On arm64 those are 16 KB, so a neighbouring guest page can share the inheritance or behaviour hint.
- **`vm_map`.** An anonymous `vm_map` allocates guest memory aligned to the host page, or to the mask. With a memory-entry object, the host's `vm_map` maps it over that guest range with `VM_FLAGS_OVERWRITE`. `mach_make_memory_entry` and `mach_make_memory_entry_64` convert the guest offset to its host address, so an entry made from guest memory and mapped again shares pages, as the test checks.
- **Fixed places.** `vm_allocate` and `vm_map` take a fixed place only where nothing is, unless `VM_FLAGS_OVERWRITE` allows it, and `mmap` with `MAP_FIXED` always replaces. On arm64, a 4 KB page that the program gave back out of a shared file cannot be taken again while the file still uses the rest of its 16 KB host page, because writes there would change the file.
- **`vm_remap`.** With `copy` it copies into new guest memory. Without `copy` it aliases the host pages with `mach_vm_remap`, which needs a host-page-aligned source and size; otherwise it returns `KERN_INVALID_ARGUMENT`.
- **`vm_region_recurse_64`** answers from the guest page table, like the existing 32-bit `vm_region_recurse`. It fills the 10.6 `vm_region_submap_info_64`, which is 64 bytes under `pragma pack(4)`: `VM_REGION_SUBMAP_INFO_COUNT_64` is 16 for the guest and 21 on the host.
- **`_host_page_size`** reports the 4 KB guest page, as `host_page_size` already does. Rosetta reports 16 KB.
- **`host_info(HOST_BASIC_INFO)`** reports `CPU_TYPE_X86` and `CPU_SUBTYPE_X86_ALL`, matching the runtime's `hw.cputype`. It forwards everything else.
- **`host_statistics64(HOST_VM_INFO64)`** scales the page counts (free, active, inactive, wired, purgeable, speculative) by host page size / 4 KB, so counts times the reported page size give bytes. The existing 32-bit `host_statistics` bridge still returns host-page counts.
- **`host_get_io_master`** is `IOMasterPort` for `mach_host_self()`.
- **Messages.** `mach_msg_overwrite`, `mach_msg_send` and `mach_msg_receive` take the same path as `mach_msg`. Headers are the same size on both sides, and complex messages may carry only port descriptors: an out-of-line descriptor has a 64-bit address on the host and is refused with `MACH_SEND_INVALID_TYPE`.
- **`mach_msg_server` and `mach_msg_server_once`** run the MIG server loop on guest buffers of `max_size + MAX_TRAILER_SIZE`, calling the guest's demux function with `cpu_call`. They follow the documented reply rules: `MIG_NO_REPLY` sends nothing; a failed request carrying descriptors is destroyed; a send-once reply is sent with a zero timeout.
- **MIG helpers.** `mig_allocate` and `mig_deallocate` map and unmap guest pages. `mig_reply_setup` forwards: the header and `NDR_record` layout are the same.
- **Strings.** `mach_error_type` and `slot_name` return guest copies of the host's static strings, cached by address. `mach_error` prints on the host's standard error.
- **Wider context.** `mach_port_get_context` and `set_context` widen the 64-bit context; `mach_port_kobject` writes the 64-bit address the header declares.

### Another program's memory (`src/bridge/other_task.c`)

- With the task port of another program that runs in 32Silicon, `vm_read`, `vm_write`, `vm_protect`, `vm_region` and `mach_port_extract_right` work on that program's 32-bit addresses. Its runtime keeps a card at a fixed address that says where its memory and its table of pages are.
- **Code written there** may be translated already. The writer notes the place on the card, and the other program forgets its translation when the next function of macOS returns, such as the `read` or `mach_msg` in which it waited. A thread that calls no function meanwhile goes on with the old code.
- **Debug registers** are kept for those who ask, without an effect.

### Threads and their state

- **`task_threads`** returns the guest's threads, not every host thread. These are the threads the runtime has attached a guest stack to: the main thread, `pthread_create` threads, libdispatch workers that ran guest code, and the signal thread. Each comes with a send right, as the call specifies. Code that suspends "all other threads" and walks their stacks, such as a conservative garbage collector, then sees only threads with guest state, and does not freeze the audio, AppKit or libdispatch threads the runtime needs.
- **`thread_get_state` and `act_get_state`** return the *guest* registers of a guest thread, from the interpreter's register file. The flavors are `x86_THREAD_STATE32` (16 words), `x86_FLOAT_STATE32` (131 words: two reserved words, the `fxsave` image from the interpreter's x87/SSE state, one reserved word), `x86_EXCEPTION_STATE32` (3 words, zero), and the tagged `x86_THREAD_STATE`, `FLOAT_STATE` and `EXCEPTION_STATE` forms.
  - A thread stopped in a bridge reports the registers of its bridge call: `esp` points at the return address.
  - `eflags` may hold stale arithmetic flags, because the interpreter computes them lazily.
  - compat32 has no register file to read, so these flavors return `KERN_INVALID_ARGUMENT` there, as they do for host threads and for other flavors. `tests/guest/mach_more.compat32.expected` records that answer for the compat32 backend (`tests/run_tests.py` uses `NAME.BACKEND.expected` where one exists).

### Documented failures

| Function | Result | Reason |
|---|---|---|
| `clock_set_time` | `KERN_NO_ACCESS` | sets the system clock |
| `kext_request`, `kmod_create`, `kmod_control`, `kmod_get_info` | `KERN_NOT_SUPPORTED` | loads or controls kernel code; the host gives the same for `kmod_get_info` |
| `host_security_create_task_token`, `host_security_set_task_token` | `KERN_NO_ACCESS` | create tasks or change security tokens: needs the host security port, i.e. privileges |
| `thread_set_state`, `act_set_state`, `task_set_state`, `task_get_state` | `KERN_NOT_SUPPORTED` | guest register state cannot be loaded into a host thread: the interpreter owns it, and a thread inside a bridge would overwrite it on return |
| `thread_create`, `thread_create_running` | `KERN_NOT_SUPPORTED` | a raw Mach thread has no guest stack or CPU state, and the guest cannot give it one (see above); Rosetta does create a host thread |
| `task_set_ras_pc` | `KERN_NOT_SUPPORTED` | restartable atomic sequences name guest program counters, which mean nothing to the host kernel; the host answers `MIG_BAD_ID` |
| `vm_allocate_cpm` | `KERN_INVALID_HOST` | needs the privileged host port, and maps physically contiguous host memory the runtime could not place in the guest window |

Calls that need the privileged host port but are harmless to forward (`host_priv_statistics`, `host_processors`, `host_processor_sets`, `vm_wire`, `thread_wire`, `mach_vm_wire`, `task_for_pid` of another process) are forwarded, and the host refuses them for an unprivileged user.

### Tests

`tests/guest/mach_more.c` covers the following. Its expected output is the program built natively for x86_64 and run under Rosetta, which still has the i386 thread-state types, with the lines above that differ by design replaced: the page size, the two 10.6 counts, the thread-state lines, and the documented failures.
- host queries;
- out-of-line arrays;
- port names and contexts;
- messages, the server loop and `mig_reply_setup`;
- the `vm_*` calls, including a memory entry mapped twice;
- `task_threads` and `thread_get_state` on the caller and on a suspended thread;
- the semaphore pairs and `clock_sleep`;
- the documented failures.

## Files (`src/bridge/files_more.c`, `src/bridge/attrlist.c`)

### ACLs and file security

- **Handles.** `acl_t`, `acl_entry_t`, `acl_permset_t`, `acl_flagset_t` and `filesec_t` are host pointers, so the guest gets opaque handles. Entries, permsets and flagsets point into their ACL, so their handles stay valid exactly as long as the host's pointers do.
- **`acl_free`** frees a handle's host object and drops the handle. Given a guest pointer, it frees guest memory instead. The calls that return memory for `acl_free`, `acl_to_text` and `acl_get_qualifier`, return guest copies (a string, a 16-byte `guid_t`) and free the host's at once.
- **Calls that change an ACL** (`acl_create_entry`, `acl_create_entry_np`, `acl_calc_mask`) may move it. They take the guest's `acl_t *`, and write back the handle of the possibly new host ACL.
- **`filesec_get_property` and `filesec_set_property`** convert per property:
  - `FILESEC_ACL` exchanges an ACL handle;
  - `FILESEC_ACL_ALLOCSIZE` is a 32-bit `size_t`;
  - `FILESEC_ACL_RAW` returns a guest copy of the raw ACL, owned by the `filesec_t` and freed with it;
  - `_FILESEC_UNSET_PROPERTY` (0) and `_FILESEC_REMOVE_ACL` (1) pass through;
  - owner, group, UUIDs and `mode_t` have the same layout on both sides.
- **The `x_np` calls.** `chmodx_np`, `fchmodx_np`, `mkdirx_np`, `mkfifox_np`, `openx_np` and `umaskx_np` take a `filesec_t` handle. `statx_np`, `lstatx_np` and `fstatx_np` fill the i386 `struct stat`. Their `$INODE64` variants fill `struct stat64`; they are registered explicitly, because `$INODE64` changes the layout.

### Attribute lists

`getattrlist`, `fgetattrlist`, `setattrlist`, `fsetattrlist`, `getdirentriesattr` and `searchfs` pack attribute values in the caller's ABI. On i386 a `struct timespec` is 8 bytes, on the host 16. Every `attrreference_t` offset after a time attribute therefore moves, and the data area starts at a different place. `attrlist.c` repacks values from a table of the attributes up to 10.13, in the order the host packs them (the bitmap's, but `ATTR_CMN_ERROR` first), with each value's kind: 32-bit, 64-bit, `timespec`, reference, or fixed bytes such as Finder info, `fsid_t`, `fsobj_id_t`, GUIDs, the volume capabilities and extents.

- **Requests.** Bits that are not in the table are rejected with `EINVAL`. The others the host refuses where macOS did, such as generation counts without `FSOPT_ATTR_CMN_EXTENDED`.
- **`getattrlist`** always asks the host for `ATTR_CMN_RETURNED_ATTRS` with `FSOPT_PACK_INVAL_ATTRS`, so every requested value is present, except that a file never has values of `dirattr` and a folder none of `fileattr`: the host is asked for the type as well, to know which. It parses the host buffer in that order and emits the i386 buffer. Unless the guest asks for `FSOPT_PACK_INVAL_ATTRS`, attributes the host reports as invalid are left out, as 10.6 did. The returned-attributes set is emitted only if the guest asked for it.
- **Lengths.** Reference data is copied after the fixed part, 4-byte aligned, with recomputed offsets. The leading length is the i386 length, clipped to the buffer unless `FSOPT_REPORT_FULLSIZE` is set.
- **`setattrlist`** and **`searchfs`'s search parameters** are repacked the other way, guest to host.
- **`searchfs`** also converts the 64-byte i386 `fssearchblock` (pointers, `size_t`s and an 8-byte `timeval`), and repacks each match the way `getdirentriesattr` repacks each entry.

### Directories, mounts and times

- **`readdir_r`, `telldir`, `seekdir` and `__opendir2`** work on the runtime's guest `DIR` streams through two helpers `system.c` now exports, `s32_dir_host` and `s32_dir_adopt`. Each has a plain and an `$INODE64` registration: the plain one fills the 264-byte i386 `dirent`, the 64-bit one the 1048-byte `dirent64`. `__opendir2`'s flags (hiding whiteouts, removing duplicates from union mounts) do not apply to the host's file systems, so it is `opendir`.
- **`scandir` and `scandir_b`** read the directory on the host. They build each guest `dirent`, call the guest's select function or block, and sort with the guest's comparator, passing the addresses of the array elements as `qsort` would. The array and the entries are guest `malloc` memory the guest frees. `alphasort` compares `d_name` at the offset of its layout: 8 plain, 21 under `$INODE64`.
- **`getdirentries`** exists only for guests built without 64-bit inodes; the 10.6 header renames it otherwise. It packs variable-length i386 `dirent` records, `d_reclen` = 8 + name + NUL rounded to 4, from a host directory stream kept per descriptor. `*basep` is the index of the batch's first entry.
- **`statfs64`, `fstatfs64` and `getfsstat64`** pass guest memory directly: the host's `struct statfs` is the i386 `statfs64` layout, a fact `system.c` asserts. The plain `getmntinfo` converts to the 272-byte i386 `struct statfs`. When the block counts do not fit 32 bits, it doubles `f_bsize` until they do, the old kernel's rule for 32-bit callers. Names are truncated to 15 and 90 bytes. `getmntinfo$INODE64` reuses the existing 64-bit bridge.
- **`utimes`, `lutimes` and `futimes`** convert the two i386 `timeval`s.
- **`sendfile`** converts `struct sf_hdtr` and its i386 `iovec`s.
- **`kevent`** converts the 20-byte i386 `struct kevent` to the host's 32-byte one and back: `udata` round-trips as the guest's 32-bit value, and `data` is clamped. `kevent64_s` is the same on both sides (asserted).
- **Memory.** `mlock`, `munlock` and `minherit` apply to the host pages that cover the guest range. `mincore` answers per 4 KB guest page from the host page that contains it.
- **`brk` and `sbrk`** keep a 4 MB guest region, allocated on first use. Breaks outside it fail with `ENOMEM`. The modern host refuses `brk` entirely.
- **Small calls.** `devname` and `getbsize` return per-thread guest copies. `fflagstostr` returns guest `malloc` memory. `setmode` copies the host's mode-change program, 4-byte `bitcmd` entries ending in a zero `cmd`, to guest memory for the guest to `free`. `getmode` reads it in place.

### Documented failures

| Function | Result | Reason |
|---|---|---|
| `mount`, `nfssvc` | -1, `EPERM` | mount and NFS server control change disks and machine-wide state and need privileges |
| `auditon` | -1, `EPERM` | changes the system audit configuration and needs privileges |
| `mlockall` | -1, `EAGAIN` | would wire the runtime's whole 4 GB guest reservation; locking specific ranges with `mlock` works |

### Tests

`tests/guest/files_more.c` covers the following. Its expected output is the native arm64 run with three lines changed: the i386 attribute buffer length (48 against the host's 56, because `timespec` is smaller), `brk` succeeding, and `mount` failing with `EPERM` rather than the host's `ENOENT` for the missing path.
- the attribute list calls, including the returned set and `FSOPT_REPORT_FULLSIZE`;
- the time setters, `statfs` and the mount lists;
- `readdir_r`, `telldir` and `seekdir`; `scandir` with functions and with blocks; and the plain-`dirent` ABI through `__asm` names;
- ACL construction, text, external form, permsets, flagsets, qualifiers and files;
- `filesec` properties with `openx_np`, `statx_np` and `chmodx_np`;
- the file flags, `setmode`/`getmode`, `devname` and `getbsize`;
- `kevent` and `kevent64`, `sendfile`, and the memory calls.

The host's APFS answers `getdirentriesattr` with an error, so the bulk path is reached but its repacking is not exercised. `searchfs` is not called, because it would search a whole volume.

## Name resolution and sockets (`src/bridge/net_more.c`)

### Results in guest memory

Every resolver result is rebuilt in guest memory as one block: the i386 structure, its pointer vectors and its strings, with addresses copied after them.

- **`hostent`** is 20 bytes; `netent` 16; `protoent` 12; `servent` 16, with `s_proto` copied separately; `rpcent` 12.
- **`addrinfo`** is a 32-byte i386 node per entry, with its `sockaddr` and canonical name appended. `freeaddrinfo` frees the guest chain node by node; the host list is freed as soon as it has been copied.
- **Static results stay per thread.** `gethostbyname2`, `gethostent`, `getservby*`, `getprotoby*`, `getnetby*`, `getrpcby*`, the `get*ent` iterators and `getnetgrent` return results that live until the same thread's next call of the same function. Each function keeps a `__thread` guest copy and frees the previous one. That matches 10.6's Libinfo, which kept these results per thread, so a guest thread never sees another thread's answer change under it.
- **Host calls are serialised.** The host's non-reentrant database functions are called under one lock, so two guest threads cannot interleave the host's static state while it is copied.
- **`getipnodebyname` and `getipnodebyaddr`** return a fresh guest block that the guest frees with `freehostent`.
- **`getnetgrent`'s three strings** are per-thread guest copies.

### No network without permission

Under `S32_NO_NETWORK`, which every test run sets, only numeric addresses and loopback names reach the host resolver:
- `getaddrinfo` answers `EAI_NONAME` for any other name;
- `gethostbyname2` and `getipnodebyname` answer "not found";
- `getipnodebyaddr` resolves only loopback addresses;
- `getnameinfo` adds `NI_NUMERICHOST` for non-loopback addresses, or answers `EAI_NONAME` if `NI_NAMEREQD` is set;
- `rcmd` fails with `ENETUNREACH`;
- `sendmsg` to a non-loopback `msg_name` fails with `ENETUNREACH`, like the existing `sendto`.

Service, protocol, network and RPC lookups read `/etc` files and are always allowed.

### Messages

`sendmsg` and `recvmsg` convert the 28-byte i386 `msghdr` and its `iovec` array. Control messages use 4-byte `CMSG` alignment on i386 and on the host, so they are passed in place. A received `SCM_TIMESTAMP` is rewritten from the host's 16-byte `timeval` to the guest's 8-byte one, and the control length shrinks to match. Descriptors passed with `SCM_RIGHTS` are host descriptors and work unchanged.

### IPv6 options

- **RFC 3542 functions.** `inet6_opt_*` and `inet6_rth_*` forward with buffer pointers converted. The 10.6 header declares `size_t *` where RFC 3542 has `socklen_t *`; both are 32 bits on i386.
- **RFC 2292 option functions.** `inet6_option_init`, `append`, `alloc`, `next` and `find` are implemented on guest memory. The 10.6 header defines `IPV6_HOPOPTS` and `IPV6_DSTOPTS` as the RFC 2292 values 22 and 23, while the host library checks for its RFC 3542 values and refuses 22. The bridge builds the hop-by-hop or destination header itself, as RFC 2292 section 6.3 describes: the 2-byte header, options aligned to `multx`·n + `plusy` with Pad1/PadN, padded to 8 bytes with the length field in 8-octet units. `cmsg_type` stays the guest's value, which the host kernel still accepts as `IPV6_2292HOPOPTS`. The pure `inet6_option_space` is the generated bridge. `inet6_option_append` is registered by hand, so the generator skips it.
- **RFC 2292 routing header.** `inet6_rthdr_init`, `add` and `getaddr` forward. The host writes its own `IPV6_RTHDR` value into the header, which its other `inet6_rthdr_*` functions expect.

### Tests

`tests/guest/net_more.c` covers the following, using only numeric addresses, `localhost` and the `/etc` databases. Its expected output is the native arm64 run, except the four RFC 2292 option lines: the host library refuses the 10.6 type values, so those lines follow the RFC instead.
- `getaddrinfo` (IPv4, IPv6, services, errors) and `getnameinfo`;
- the `hostent` calls and every database family;
- the IPv6 option and routing helpers;
- `sendmsg` and `recvmsg` with two `iovec`s and `SCM_RIGHTS`;
- `bindresvport_sa`, which the host refuses without privileges.

`rcmd` and `rcmd_af` are not run, because they would try to open a remote shell connection.

## The rest of the C library (`src/bridge/libc_more.c`, `src/bridge/stdio_more.c`, `src/bridge/libc.c`)

### Sorting and searching

- **Block comparators.** `qsort_b`, `mergesort_b`, `heapsort_b`, `psort_b` and `bsearch_b` reuse `libc.c`'s guest comparator machinery, with the block's `invoke` as the function and the block itself as the first argument.
- **`psort` and `psort_r`** (parallel sorts on 10.6) are `qsort` and `qsort_r`. `heapsort_b` is the merge sort, as the existing `heapsort` is; any correct sort satisfies its contract.
- **`radixsort` and `sradixsort`** sort the guest's array of string pointers on the host, by the 256-byte weight table and the end byte. Equal keys keep their input order, so both are stable and deterministic.

### Formatted and wide I/O

- **`fwprintf`, `vfwprintf`, `wprintf` and `vwprintf`** convert the guest's wide format to UTF-8 and run the runtime's guest-varargs formatter. They decode the result back to wide characters and write it with the host's `fputwc`, so the stream's orientation and the host locale's encoding apply.
- **`fwscanf`, `vfwscanf`, `wscanf` and `vwscanf`** convert the format and scan the stream's bytes with the runtime's scanner. Conversions that store wide strings (`%ls`, `%lc`) store bytes.
- **`vscanf`** and the internal **`__svfscanf`** use the byte scanner.
- **The single-character calls** (`fgetwc`, `getwc`, `fputwc`, `putwc`, `ungetwc`, `getwchar`, `putwchar`, `fwide`) and `fgetws` forward to the host stream: `wchar_t` and `wint_t` are 32 bits on both sides.
- **`fgetln`** copies the host's internal line into a guest buffer kept per stream. As with the real call, the buffer is valid until the next read on that stream.
- **`funopen`** gives the host a cookie record whose read, write, seek and close trampolines call the guest's functions. Data moves through a guest scratch buffer, because the host hands its own buffer. The seek offset is a 64-bit `fpos_t` in two words, and the result comes back in `edx:eax`.
- **Locking and buffering.** `flockfile`, `ftrylockfile`, `funlockfile`, `fpurge`, `getw`, `putw` and `setbuffer` forward on the host `FILE`. With `setbuffer` the guest's buffer becomes the host stream's buffer.
- **`gets`** reads to the newline without a bound, as it always did.
- **Static strings.** `ctermid`, `ttyname`, `ptsname` and `getpass` return per-thread guest copies of the host's static strings. `tempnam` returns guest `malloc` memory. `mktemp` edits the guest's template in place.

### Other C library calls

- **`getopt`** keeps guest copies of `optarg`, `optind`, `opterr`, `optopt` and `optreset` (new data symbols, with `optind` and `opterr` starting at 1). It copies them to the host's before each call and back afterwards. `optarg` is mapped to the matching guest argument string by its offset. The host's argument vector is rebuilt from the same guest strings on every call, so the host's saved position in the current argument stays valid. A lock serialises callers, since the state is process-wide on both sides.
- **`getsubopt`** converts its pointers in and out, and also sets `suboptarg`.
- **`getprogname` and `setprogname`** use the guest's `__progname`.
- **Faults while the program ends.** One thread runs the exit handlers, and they destroy objects that other threads still use. macOS reports that as a crash of a program that was ending anyway. Here a thread that faults or calls `abort` meanwhile waits for the end, and the program ends with its exit status after at most two seconds (`s32_leave_to_exit`, test `exit_beside_fault`). Java does this to Flash CS6: it answers `SIGTERM` by calling `exit` on a thread of its machine.
- **`atexit_b`** copies the block with the guest's `_Block_copy` and registers its `invoke` with the block as argument, on the same exit list as `atexit` and `__cxa_atexit`.
- **`panic`** formats its message, prints `panic: ...` with a guest backtrace, and aborts.
- **Time.** `asctime_r`, `ctime_r`, `timelocal`, `strptime` (which returns a pointer into the guest's input), `getdate` (with a per-thread guest `tm`; `DATEMSK` is the guest's environment) and `wcsftime` use `system.c`'s `tm` conversions, which are now exported.
- **Large integer division.** `lldiv` and `imaxdiv` return their 16-byte structures through the hidden pointer and pop it, as i386 does for structure results over 8 bytes.
- **`wcstoul`** narrows to the i386 `unsigned long`. It parses with the host's 64-bit `wcstoull`, keeps the C rule that a negated value wraps modulo 2^32, and reports `ERANGE` with `ULONG_MAX` (0xffffffff) beyond 32 bits. The expected output for that line comes from the C standard, since the host's `unsigned long` is 64 bits. `wcstoll`, `wcstoull`, `wcstoimax` and `wcstoumax` return 64 bits.
- **`initstate` and `setstate`** use the guest's state array in place. The host's initial internal state is handed to the guest as a small token, so `setstate(initstate(...))` restores it. `seed48` returns a per-thread guest copy of the previous seed.
- **Pointer conversions.** `mbsnrtowcs`, `wcsnrtombs` and `wcstok` convert their in/out pointers; `mbstate_t` is 128 bytes on both sides. `wcsncat` is implemented on guest memory. `wcspbrk` and `memccpy` return guest pointers.
- **The `cget*` capability database** converts the database vector. It returns records, strings and `cgetustr` results as guest `malloc` copies, and `cgetcap`'s result as a pointer into the guest's record.
- **`___runetype`, `___tolower` and `___toupper`** (three underscores in C, four in the symbol) forward. `crypt`, `getusershell` and `l64a` return per-thread guest copies. `sysctlnametomib` widens the `size_t` length. `dlopen_preflight` answers yes for an i386 Mach-O image, or for a system library path the loader resolves to bridges.
- **`syscall`** has no generic conversion, because arguments may be guest pointers. It runs `getpid`, `getppid`, `getuid`, `geteuid`, `getgid`, `getegid`, `sync`, `read`, `write`, `close` and `thread_selfid`, with pointers converted. Every other number returns -1 with `ENOSYS`. On 10.6 an unknown number raised `SIGSYS`, and the host still does; a known number outside this list worked.

### Tests

`tests/guest/libc_more.c` covers the following. Its expected output is the native arm64 run with one line changed, `wcstoul`, for the 32-bit `unsigned long`.
- `getopt` and `getsubopt`, `getprogname`, and `atexit_b`;
- the three-underscore ctype calls, `crypt`, `getusershell` and `l64a`;
- the time calls, the integer and memory helpers, the random state and the wide-string functions;
- the capability database, `sysctlnametomib`, `dlopen_preflight` and `syscall`;
- every sort and search variant, the stream calls, a `funopen` cookie stream, and the wide I/O;
- `tempnam`, `mktemp`, `ctermid`, `ttyname` and `ptsname`.

`getpass`, `gets`, `getchar_unlocked`, `getwchar`, `wscanf`, `vscanf` and `panic` need a terminal or end the process, so they are not run.

## What libSystem gained later (`src/bridge/libc_newer.c`)

- **Unfair locks** use the program's 32-bit word, which the kernel waits on.
- **The log** (`os_log`, `os_activity`) answers as one that is switched off: no message is written, and activity functions run what they are given.
- **Streams in memory** (`fmemopen`, `open_memstream`) are host streams. The text of `open_memstream` grows in a guest block; its address and size are stored whenever the stream writes its buffer out, which `fflush` and `fclose` do.
- **`getifmaddrs`** builds its list in one guest block, freed by `freeifmaddrs`.
- `getentropy`, `clonefile`, `mkdtempat_np`, `sysdir_start_search_path_enumeration`, `wcpncpy`, `fgetwln`, `stravis`, the counted and wide `regcomp` forms and the UUID lookups of users and groups forward with their structures converted.
- **The unwinder.** Programs built for 10.7 and later take `_Unwind_RaiseException` and its family from libSystem instead of libgcc_s. The loader binds those names to the program's 32-bit unwinder, which it loads when nothing else has.

- **Attributes** by folder and in bulk (`getattrlistat`, `setattrlistat`, `getattrlistbulk`) are packed for 32 bits like those of `getattrlist`. `getattrlistbulk` gives the host the program's options, so without `FSOPT_PACK_INVAL_ATTRS` only the values of the returned set are in an entry.

`tests/guest/libc_newer.c`, `tests/guest/libc_newer_files.c` and `tests/guest/unwind_from_libsystem.c` cover them.

## The emulated system and process data

- **System version.** By default Gestalt reports Mac OS X 10.6.8, or the last release of the SDK that the program names in its file or its Info.plist, or of the system its Info.plist asks for (`S32_OS_VERSION` in [running.md](../running.md)); [system-release.md](system-release.md) lists what else follows it. With 10.6.8, a guest that opens `/System/Library/CoreServices/SystemVersion.plist` gets a 10.6.8 plist (`ProductVersion` 10.6.8, build 10K549) written once to `$TMPDIR/32Silicon/`. The path is swapped where the guest names it: `open`, `fopen`, `freopen`, `stat`, `lstat`, `access`, the Foundation readers that take a path or file URL (`dictionaryWithContentsOfFile:` and the other `...ContentsOfFile:`/`...ContentsOfURL:` selectors, `contentsAtPath:`, file handles and input streams) and `CFURLCreateDataAndPropertiesFromResource`/`CFReadStreamCreateWithFile`. Host frameworks keep reading the real file. Big Sur's answer for old binaries, `SystemVersionCompat.plist`, is gone from the current host.
- **Data symbols.** `vm_page_size` (4096), `vm_page_mask`, `vm_page_shift`, `timezone$UNIX2003` and `daylight` (refreshed by `tzset`), the five `in6addr_*` addresses, `h_errno`, `malloc_logger` (NULL) and `kCFCoreFoundationVersionNumber` (550.43, 10.6.8's) are guest data. An unbridged data import points at bridge stub bytes, which read as `0xcccccccc`.
- **`dlsym`** on a host library handle or `RTLD_DEFAULT` also finds the host's CF string constants and the scalar constants its BridgeSupport files describe, as `NSLookupSymbolInImage` already did. What `libs32.dylib` holds of the system's libraries (`objc_msgSend`, `setjmp`, the blocks runtime) is found through their handles too, by `dlsym`, `NSLookupSymbolInImage` and `CFBundleGetFunctionPointerForName` alike. Constants of later systems that are numbers (`NSFontWeightLight`, `kCLLocationCoordinate2DInvalid`) have their widths in a table in `objc_foundation.m`; `tests/guest/newer_constants.m` covers them.
- **Thread IDs.** A guest `pthread_t` is the thread's TSD block. A joinable thread keeps it after it exits, until it is joined or detached, so a new thread cannot take the ID of one still waiting to be joined.
- **Heap.** `malloc_size` reports a block's whole capacity, and the guest may use all of it: `realloc` keeps every usable byte, and a recycled block is zeroed to its capacity. The link of a freed small block is in its first word and once more in front of it, so a program that writes into a block it has freed is told of in the log and goes on. `malloc_zone_check` returns 0 when the program wrote over the heap, and `S32_HEAP_CHECK` in [running.md](../running.md) finds where.
- **Legacy dyld.** `NSCreateObjectFileImageFromFile` and `...FromMemory` accept only i386 `MH_BUNDLE` images, as the 10.6 header says: other Mach-O files are `NSObjectFileImageInappropriateFile` and a file without an i386 slice `NSObjectFileImageArch`. `NSLinkEditError` describes the last image `NSAddImage` could not load on the calling thread. `NSUnLinkModule` unloads a module: its terminators run, the callbacks for removed images are told, and the next `NSLinkModule` starts it with fresh data. The same object file can be linked several times. An unloaded library keeps its place, and a crash report still names it: loaded again with the same bytes, even from a file that was written anew, it starts there afresh. The memory goes back when the file has changed, or when unloaded libraries take more than 128 MB. A library with constant strings or Objective-C classes always keeps it. A library that cannot be loaded leaves nothing behind.

## All documented failures

| Function | Result | Reason |
|---|---|---|
| `settimeofday`, `clock_settime`, `adjtime` with a delta | -1, `EPERM` | set the system clock |
| `clock_set_time` | `KERN_NO_ACCESS` | sets the system clock |
| `mount`, `nfssvc`, `auditon` | -1, `EPERM` | change disks or machine-wide state; need privileges |
| `kext_request`, `kmod_create`, `kmod_control`, `kmod_get_info` | `KERN_NOT_SUPPORTED` | load or control kernel code |
| `host_security_create_task_token`, `host_security_set_task_token` | `KERN_NO_ACCESS` | need the host security port (privileges) |
| `pthread_setugid_np` | -1, `EPERM` | per-thread credentials need privileges |
| `vm_allocate_cpm` | `KERN_INVALID_HOST` | needs the privileged host port; maps contiguous host memory outside the guest window |
| `mlockall` | -1, `EAGAIN` | would wire the whole 4 GB guest reservation |
| `thread_set_state`, `act_set_state`, `task_set_state`, `task_get_state`, `thread_create`, `thread_create_running`, `task_set_ras_pc` | `KERN_NOT_SUPPORTED` | guest register state and guest program counters cannot be given to host threads or the host kernel |

## Conflicts between headers, documentation and the host

- **`long double` size.** The task description says 12 bytes. On i386 Darwin it is 16 bytes (`sizeof`, alignment and argument slot), of which 10 are significant; 12 is the Linux i386 size. Checked with clang for `i386-apple-macos10.6`.
- **`dispatch_time_t`.** On 10.6 Intel the uptime values were nanoseconds, because the timebase was 1/1. Here they are host ticks, which is consistent with the runtime's `mach_absolute_time`.
- **Global queue labels** are the host's `com.apple.root.*-qos` names, not 10.6's `*-priority` names.
- **`strsignal`** returns "Interrupt: 2" on the host, where 10.6 returned "Interrupt".
- **`IPV6_HOPOPTS` and `IPV6_DSTOPTS`** are 22 and 23 (RFC 2292) in the 10.6 header. The host library expects the RFC 3542 values, so the RFC 2292 option functions are reimplemented (above).
- **`inet6_opt_next` and `inet6_opt_find`** take `size_t *` in the 10.6 header and `socklen_t *` in RFC 3542. Both are 32 bits on i386.
- **`getdirentries`** is renamed to an unresolvable symbol by the 10.6 header when 64-bit inodes are in effect, the default for 10.6 targets. Only guests built for the old ABI can call it.
- **`brk`** works on 10.6 (within an emulated region) but always fails on the modern host. 32Silicon keeps the 10.6 behaviour.
- **`syscall`** with an unknown number raises `SIGSYS` on the host, as it did on 10.6. 32Silicon returns `ENOSYS` for every number outside its list.
- **`pthread_getugid_np`** is no longer declared by the host SDK, though the host still exports it. It is answered as the host answers, not forwarded.
- **Page size.** Rosetta reports 16 KB pages to x86_64 processes, and the arm64 host has 16 KB pages. The guest sees 4 KB, the i386 page.
- **Thread guard size.** The default thread guard is one 4 KB guest page, where the arm64 host gives 16 KB.
- **`log1pl` under Rosetta.** Rosetta's x87 computes `log1pl(1e-10L)` wrong in the ninth digit.

## Untested

- **compat32.** Everything above runs on the arm64 interpreter in the test suite. GCD, `long double`, `fenv` and signals were also run on the x86_64 build's compat32 and interpreter backends. The other families were not.
- **Signal delivery from other processes** (`kill` from outside) and `SIGCHLD` handlers. Delivery from timers, `raise`, `kill` of self and `pthread_kill` is tested.
- **`searchfs`** (it would search a whole volume) and the repacking in `getdirentriesattr` (APFS refuses the call).
- **`rcmd`, `rcmd_af`, `getpass`, `gets` and the stdin readers.**
- **Mach exception ports.** They forward, but no test raises an exception into one.
- **`dispatch_main` while other guest threads are running**, and sources of type `MACH_SEND`, `MACH_RECV`, `PROC`, `SIGNAL`, `VNODE` and `WRITE`. Timer, data-add, data-or and read sources are tested.
- **`exec` of a fat i386/PPC binary**, and `exec` with `S32_GUEST_LIBRARIES` set.
