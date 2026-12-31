# Writing bridges

A bridge is host code that implements a function or data symbol a 32-bit guest imports from macOS. This page is the contract every bridge module follows.

## The one rule

**No game-specific code.** Never test a bundle identifier, executable name, title or code address. Bridges implement an API's documented behaviour, plus the observable quirks real macOS had that software relied on. If a program needs something odd, find the general rule behind it.

## Structure

- Each framework family has its own file in `src/bridge/` with one `bridge_<name>_register()` that calls `bridge_register` on a static table of `BFN("_symbol", function)` and `BDATA("_symbol", size, initializer)` entries. Add the file to `SOURCES` in the `Makefile` and the register call to `register_bridges()` in `src/host_library.c`. A file that needs nothing but libSystem and libobjc can go into `CORE_SOURCES` too, with its register call in `bridge_init()` in `bridge.c`; its functions then work without opening the frameworks. A bridge that forks calls `s32_host_before_fork()` first.
- Names are the guest's: a leading underscore, plus any `$UNIX2003`-style suffix. Suffixes that only change error semantics fall back to the base name automatically; register a suffixed name explicitly only when its ABI differs.
- `BRIDGE(name)` declares `static void name(struct gcall *c)`. Arguments are 32-bit words: `A(c, i)` for a raw word, `AS` for a string, `AP` for a pointer, `AD` for a double occupying two words, `AF` for a float, `AQ` for a 64-bit value occupying two words. Return with `R32`, `R64` (`edx:eax`), or `RD` for float and double results, which are returned in x87 `st0`.
- A struct returned by value is returned in `eax`/`edx` if its size is 1, 2, 4 or 8 bytes. Larger ones are written through a hidden first-argument pointer; the callee returns that pointer in `eax` and pops it, so set `c->pop = 4`. In that case the visible arguments start at `A(c, 1)`.
- Variadic functions read their arguments from the guest stack with `struct gva` (`format.h`). The first variadic argument is at `c->sp + 4 * (number_of_fixed_args + 1)`.

## Guest memory

- Guest addresses are `uint32_t`. Convert them with `g2h()` (address to host pointer), `gp()` (same, but 0 becomes NULL) and `h2g()` (host pointer inside the guest window back to an address). **Never cast a guest address to a pointer.** On arm64 the guest window is not at host address 0.
- `gr32`/`gw32` and friends read and write guest memory. Memory the guest will own comes from `gmalloc`/`gcalloc`/`gstrdup`; runtime-lifetime data comes from `bridge_data_alloc`.
- Host pointers outside the guest window (host heap, AppKit objects, constant tables) must never be handed to the guest. Copy the data into guest memory, or use a handle.
- **i386 layouts differ.** `long`, `size_t` and pointers are 4 bytes; `CGFloat` is `float`; `NSInteger` is `int`. `double` and 64-bit integers are only 4-byte aligned inside structs. Write packed `aligned(4)` mirror structs in `gabi.h` (or your module's own header), with `_Static_assert`s on their size.

## Host objects

Any opaque host pointer the guest holds (a `CFTypeRef`, `id`, `AudioUnit`, `CGLContextObj`, `ComponentInstance`, and so on) is a **handle** (`handles.h`). A handle is the guest address of a 16-byte proxy `{isa, magic, host pointer}`.
- `handle_for(host)` returns the same handle for the same host pointer every time.
- `handle_host(h)` maps back, and returns NULL for anything that isn't a handle.
- `handle_drop(h)` forgets a handle once its host object is gone.
- `handle_for_opaque(host)` is the same as `handle_for`, but for host pointers that are not CF or Objective-C objects: your own records, `AudioComponentInstance`s, CGL objects. It never consults the isa provider.

The Objective-C bridge installs an isa provider, so a guest `objc_msgSend` to a handle can be recognised and forwarded to the host object. It also hooks `handle_for` and `handle_host`: an instance of a guest class is its guest block rather than a handle, and a host class is its class mirror. Convert objects through `handle_host`/`s32_cf_from_guest` and `handle_for`/`s32_cf_to_guest`, never by testing `handle_is` alone.

CoreFoundation and Objective-C objects cross the boundary through two functions:
- `s32_cf_from_guest(value)` returns the host object for a guest value. The value can be a handle or one of the guest's own constant strings (a `__cfstring` entry); 0 gives NULL.
- `s32_cf_to_guest(object)` returns the handle for a host object.

Neither function changes retain counts. A handle mirrors exactly the references the host API gave out, so a Create/Copy result passed to the guest is released later by the guest's own `CFRelease`.

## Calling guest code

`cpu_call(function, args, n)` runs a guest function and returns `edx:eax`; `cpu_call_fp` returns its `st0`. It works from any host thread: a thread the guest has never used gets a guest stack automatically, which covers audio I/O threads, CFRunLoop timers and AppKit callbacks. Calls nest freely.

To give a host API a callback that lands in guest code, pass a host trampoline that recovers the guest function and guest context from your own record, then calls `cpu_call`.

## Environment switches every bridge honours

- **`S32_HEADLESS=1`:** no visible windows, no activation, no focus or cursor changes, no display capture or mode switches. Windows can exist, but render offscreen. `S32_HEADLESS_SCREEN=1512x982` makes the main screen that size, `1512x982@2` with two pixels per point, `2560x1440@2/3840x2160` on a screen that has fewer pixels than such a desktop. `S32_CAMERA_STRIP=32` takes the place beside a MacBook's camera off its top.
- **`S32_MUTE=1`:** nothing reaches the speakers. Let the guest render into the buffers as usual, then zero them before they reach the device. Muted runs must be verifiably silent. Every output path (output AudioUnits, HAL IOProcs, Sound Manager channels) ends in an `audio_tap` (`audio.h`), which records the rendered audio for `S32_AUDIO_CAPTURE`, zeroes it, and measures the bytes it hands to the device; a muted output whose tap cannot be installed does not start.
- **`HOME`:** every home-relative location the guest can learn comes from the `HOME` environment variable. After a program that runs as root has switched to a user (`seteuid`), it comes from that user's record, as in Core Foundation. That covers `NSHomeDirectory`, `FSFindFolder`, `CFCopyHomeDirectoryURL`, Application Support, Preferences and Caches. Tests redirect `HOME` to a scratch folder and must never touch the real user's files.
- **Preferences:** guest preferences (`CFPreferences*`, `NSUserDefaults`) never go to the host's preference system. They live in `$HOME/Library/Application Support/32Silicon/Preferences/<domain>.plist`, read and written by the bridge through `s32_prefs_*` (`objc.h`).
- **Shared folders:** programs may no longer make files in `/Library/Application Support` and `/Library/Preferences`, nor in most folders in them. What cannot be made there goes to `$HOME/Library/Application Support/32Silicon/Library/…`, and the C, File Manager and Cocoa calls find and list it under the path the program gave (`old_paths.c`). What installers put into the shared folder stays visible and comes first. A new call that takes a path gets it through `s32_system_file`, `s32_new_file` where it may make something, or `s32_read_file` where it reads what is in the file.
- **Application Support without a domain:** a Mac answers `FSFindFolder` with the shared folder when a program names no domain. The bridge answers with the user's, because every call can write there. The same calls then look in the shared folder for what the user's does not have, and list both together. A folder that is only in the shared one is made in the user's when it is asked for.

## Testing

- **Guest test programs** go in `tests/guest/`. A C program is `NAME.c`; C++ is `NAME.cc`, built against the guest libstdc++. Each has its expected stdout in `NAME.expected`, and `make test` runs every program on every CPU backend.
- **Audio:** the runner sets `S32_MUTE=1` and a per-run `S32_AUDIO_CAPTURE`. `tests/guest/audio_check.h` reads the capture back to check what the guest rendered, and the `.stats` file to check that only zeros reached the device.
- **Bundled programs:** a directory `tests/guest/app_NAME/` is built into `build/guest/app_NAME.app`, for APIs that read from the main bundle. Its `resources.txt` becomes the bundle's `app_NAME.rsrc` resource file, its `localized.txt` `English.lproj/Localized.rsrc`, one resource per line: `TYPE ID [name]: hex bytes`, written as stored on disk (big-endian).
- **Prerequisites:** a test whose `NAME.requires` lists bridged names the runtime lacks is reported as skipped, not failed.
- **Declarations:** modern SDK headers may not declare 32-bit-only APIs; declare the prototypes yourself in the test.
- **Linking:** the linker binds unknown imports to libSystem. The runtime resolves bridges by name, so that is fine.
- **Expected output:** where possible, produce it by building the same test natively on the host (`clang -arch x86_64` or `arm64`) and running it, so expected output comes from real macOS.
- **Games:** `python3 tests/games.py [names]` boots the game bundles in `build/games` headless with a scratch `HOME` and prints where each one stops. `tools/make_test_bundle.py` builds such bundles.
