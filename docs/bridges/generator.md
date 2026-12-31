# Generated host bridges

`tools/gen_c_bridges.py` writes `src/bridge/generated_c.h`; `src/bridge/generated.c` runs it. Each entry is a host function name and a signature: one letter for the result, then one per argument, a letter sometimes followed by numbers in braces. The generator's docstring lists every letter. This page records how the conversions behave and why some families are left out.

## Frameworks

CoreFoundation, CoreGraphics, CoreText, ImageIO, CoreVideo, OpenAL, CommonCrypto, CoreServices, ApplicationServices, Security, CFNetwork, DVDPlayback and the C library as before, plus SystemConfiguration, DiskArbitration, IOSurface, ForceFeedback, CoreMIDI, IOKit (with `IOKit/hid` and `IOPMLib.h`), OpenGL, AGL, CoreAudio, AudioToolbox and AudioUnit. The runtime links Security, DiskArbitration and IOSurface so their symbols resolve.

The C library's output is unchanged: the new rules apply only to the other frameworks, and in the frameworks scanned before, a function the old rules already handled keeps its old signature.

## Functions newer than Mac OS X 10.6

`src/bridge/newer_functions.h` is a second table for the same engine, written by hand: Core Media, Video Toolbox, Audio Toolbox, Core Graphics, Core Text, ImageIO, Security and others from Mac OS X 10.7 on, and older ones the generator's rules leave out. Its callback signatures are written out in parentheses, and it has more letters:

- `V(signature)`: a block of the program. The host gets a block that calls it with the converted arguments and keeps a copy of it.
- `D`: a dispatch object, the one `dispatch.c` knows by that handle.
- `E{n}`: a structure of n 8-byte words by value, such as `CMTime` (3) and `CMTimeRange` (6).
- `X(signature)`: a pointer to a structure of a callback and its context.
- `x` as a result: a pointer the program gave earlier.

`tests/guest/newer_media.c` covers them, and `newer_frameworks.m` what AppKit, Core Text, Security, IOKit and Media Accessibility gained.

**Bridged by hand** are the functions that need more than a conversion:

- `xpc.m`: objects, dictionaries, arrays, connections, endpoints and transactions of libxpc. An object is a handle; a type (`XPC_TYPE_STRING`) and an error (`XPC_ERROR_CONNECTION_INVALID`) are guest symbols that stand for the host's. Shared memory, `xpc_main`, sessions and activities are missing.
- `compression.c`: libcompression. The program's `state` stands for the host's stream; the four public fields are copied before and after each call.
- `system_log.c`: the lists of the message log (`asl_append`, `asl_next` and others of 10.10), which hold references to their messages.
- `accelerate.c`, `veclib_newer.h` and `runtime/libs32/vector_math.c`: see [cf-cg-misc.md](cf-cg-misc.md).

**Missing** from what 10.7 to 10.13 added, because no 32-bit program seen so far asks for them: the audit library, GSS, policies of Open Directory, the CUPS protocol calls, OpenCL's `gcl_` functions, `sparse_` and `la_` of Accelerate, extensible `printf`, Core Media I/O, typed arrays of JavaScriptCore, processing taps of audio queues, custom Security transforms, and the functions of Metal, Map Kit, Game Controller and Vision.

## Conversions

- **32-bit longs.** On i386, `SInt32`, `UInt32`, `OSStatus`, `Fixed` and friends are `long`; on the host they are `int`. Both are four bytes, so they pass as `i`/`I`, and a pointer to one is identical data. A pointer to a `long` that is also `long` on the host is widened (`w`/`W`) only when its name is a count, size, length or index (`numberOfEncodings`, `actualLength`), never when it reads as an array (`outDocumentIDsArray`, `numErrsArray`).
- **CF types** come from every BridgeSupport file, subframeworks included (CSIdentity, SearchKit, Metadata, LaunchServices, SystemConfiguration), and from typedefs that rename one (`SCBondInterfaceRef` is an `SCNetworkInterfaceRef`). The emulated-type check still uses only the top-level BridgeSupport types, so a CF type a hand-written bridge emulates (`HIShapeRef`, `AXUIElementRef`, `IOHIDManagerRef`) keeps blocking.
- **Ownership.** `CF_RETURNS_RETAINED` on a function makes its CF result owned (`k`). `CF_CONSUMED` arguments (`K`) are retained before the call, as `iokit.c` does, so the guest keeps the reference it passed. A CF object written through a pointer is `O` when the name, the error parameter or `CF_RETURNS_RETAINED` says it is owned, and otherwise `b`, but only for out-parameter names (`out…`, `…Out`, `str`, `url`, `item`) and never in Release, Dispose or Free calls. Handles mirror the host's references, so ownership changes nothing but whether a tagged string is settled into guest memory.
- **Opaque host objects** (`h`, `H`): a pointer to a structure no header defines, declared in a framework header, and not used by a hand-written bridge. `AuthorizationRef`, `TECObjectRef`, `FSEventStreamRef`, `CGPDFDictionaryRef`, `CAClockRef` and `CollatorRef` are all examples. The guest holds a handle (`handle_for_opaque`). Handles are never dropped: if the host frees an object and reuses its address, the same handle refers to the new object. `H` passes the guest's current value in and writes the result back, so `UCDisposeCollator(&c)` both sees the collator and clears it. Dispatch objects and C-library types (`acl_t`) are not handles, since the runtime manages those itself.
- **CGFloat pointers.** A pointer to one `CGFloat`, `CGPoint`, `CGSize` or `CGRect` is converted float to double for the call (`e`), and back afterwards if it is not const (`m`). An array is converted only when the next or previous argument is its count (`CGContextAddLines(c, points, count)`, `CGFontGetGlyphBBoxes(font, glyphs, count, bboxes)`): `a{n,k}` and `M{n,k}`, with n floats per element and the count in argument k. A count of 2^20 or more passes NULL. Arrays without a count next to them (`components`, `CTRunGetAdvances`) are left out.
- **CFRange \*** (`n`) is converted in and back out.
- **UnsignedWide and wide by value** (`U`) are two 32-bit words on both sides. The `Wide…` arithmetic returns its target pointer (`J{k}`), which is the guest's own argument.
- **Structures** passed by pointer whose fields differ in size are converted field by field from clang's record layouts (`r` in, `u` in and out, `j` out only for `Get…Context` calls). A field may be an integer, float, `long`, CGFloat, a CF object, an opaque handle, a function pointer, or a `void *` whose name marks it as context (`info`, `context`, `refcon`). Anything else (data pointers, unions, bitfields, arrays, nested pointer types, address-carrying integers such as `CSSM_HANDLE`) leaves the function to hand-written work. Today this covers the CF-style client contexts (`SCDynamicStoreContext`, `CFFileDescriptorContext`, `CFMessagePortContext`, `CFTreeContext`, `WSClientContext`, `CSIdentityQueryClientContext`). A structure whose layout is the same on both sides is passed through as before; the size of the whole structure must now match as well, which removed `FSFileSecurityCreateWithFSPermissionInfo` (its host `FSPermissionInfo` holds an `FSFileSecurityRef`).
- **Strings.** A returned `const char *` is copied into guest memory as before; returned byte pointers (`const UInt8 *`) are left out, since their length is not a string's.

## Callbacks

A function-pointer argument (`F{i}`) becomes a libffi closure that calls the guest function with `generated_callbacks[i]`. That signature converts what the host passes:

- integers, floats and CGFloats;
- CF objects (borrowed handles);
- opaque objects (handles);
- `x`, the guest's context pointer;
- `z`, a C string copied into guest memory for the duration of the call;
- `y{n}`, a pointer to n bytes copied into guest memory and back after the call (`Boolean *`).

The callback's result converts the other way, including CF objects (ownership passes as the API documents), handles and context pointers.

- **Contexts.** A `void *` context argument of a call that takes a callback is passed as its host address in guest memory, and comes back to the guest unchanged. A callback with more than one `void *` parameter is not generated, since only one of them can be the context (`CFMachPortCallBack`'s message, `CGBitmapContextReleaseDataCallback`'s data). A pointer the host passes that is not in guest memory reaches the guest as NULL, with a warning.
- **Lifetime.** There is one closure per guest function and callback signature, and it lives for the whole run. The host may keep it, drop it or hand it back. So an unregister call that takes the callback as `void *` (`DAUnregisterCallback`, letter `G`) finds the same closure, and a `Get…CallBack` result (letter `F`) maps the closure back to the guest function. A host function pointer the guest never supplied reaches the guest as NULL.
- **Threads.** Closures call `cpu_call`, which gives a thread the guest has never used a guest stack of its own. Run loop, DiskArbitration, IOKit notification and SearchKit callbacks therefore work on whatever thread the host uses.
- **Emulated types.** A callback whose parameters include an emulated type is not generated (the `FSVolumeMountUPP` callback receives an `FSVolumeRefNum`, a refnum the File Manager emulates). An enum result such as `CFComparisonResult` is not emulated.

## UPPs

On 32-bit Intel macOS a UPP is the function pointer itself. `New…UPP` (`@n`) returns its argument, `Dispose…UPP` (`@d`) does nothing, and `Invoke…UPP` (`@i{w}`, `@f{w}` for a floating-point result) calls the guest function with the w argument words before it, without leaving the guest. The emulated-header rule does not apply to them, but the emulated-type rule does, so an `Invoke` whose arguments are emulated objects (`InvokeOSLAccessorUPP` takes `AEDesc`s) is left to the Apple event work.

## Families the generator leaves out

| Rule | Functions | Why |
|---|---|---|
| Emulated by the runtime | `AE…`, `ATS…`, `AX…`, `HIShape…`, `Pasteboard…`, `OSA…` and their UPPs | the Apple event, font, accessibility and Carbon work emulates them |
| Audio output outside the audio tap | `AudioQueue…`, `DVD…` | muted runs must end every output path in `audio_tap` |
| Opens a device | `IOHID…`, `FF…`, `IOServiceOpen…`, `IOConnect…`, `IOServiceRequestProbe`, `IOServiceAuthorize`, `IOPMFindPowerManagement`, `MIDIBluetoothDriver…` | the runtime reports no HID manager and opens no device or user client |
| Privileged or machine-wide | `IOPMSleepSystem`, `IOPMSetAggressiveness`, `IOPMSchedulePowerEvent`, `IOPMCancelScheduledPowerEvent`, `IOCatalogue…`, `IORegistryEntrySetCFProperty`/`…Properties`, `SCPreferencesCommitChanges`/`ApplyChanges`/`Lock`/`Unlock`/`SetComputerName`/`SetLocalHostName`, `SCDynamicStoreSetValue`/`SetMultiple`/`AddValue`/`RemoveValue`/`NotifyValue`, `SCNetworkInterfaceSetMTU`/`SetMediaOptions`/`ForceConfigurationRefresh`/`RefreshConfiguration`, `CSIdentityCommit…`, `AuthorizationRightSet`/`Remove`, `AuthorizationExecuteWithPrivileges`, `SecKeychainSetDomain…`, `SecTrustSettingsSet…`/`Remove…`/`Import…`, `SecIdentitySetSystemIdentity`, `MIDIRestart`, `MIDISetSerialPortOwner`, `MIDISetupInstall`/`Add…`/`Remove…` | they need root or change machine-wide state; they are candidates for documented failures (`kIOReturnNotPrivileged`, `kSCStatusAccessError`, `errAuthorizationDenied`) |
| Reaches the network | `CFStreamCreatePairWithSocketTo…`, `CFStreamCreatePairWithPeerSocketSignature`, `CFSocketRegister…`/`Unregister`/`CopyRegistered…`, `FSMountServerVolume…`, `SCNetworkCheckReachabilityByName`, `SCNetworkReachabilityCreateWithName`, `SCNetworkConnectionStart`/`Stop`, `WSMethodInvocationInvoke` | they need the loopback checks `cf_stream.c` makes under `S32_NO_NETWORK` |
| Shows host UI | `CFUserNotification…`, `CFNetDiagnosticDiagnoseProblemInteractively`, `ICEditPreferences` | headless runs answer dialogs through the runtime, as `CFUserNotificationDisplayAlert` does |

No documented failure is generated: the privileged calls stay unbridged for hand-written failures.

## Suppressed in headless and muted runs

| Prefix | When | Result |
|---|---|---|
| `CGEventPost…`, `CGPost…Event`, `CGInhibitLocalEvents`, `CGDisplayCreateImage…`, `CGWindowListCreateImage…`, `CGDisplayStream…` | headless | 1000 (`kCGErrorFailure`) or 0 |
| `CGEventTapPostEvent`, `CGEventTapCreate…`, `UAZoomChangeFocus` | headless | 0 / NULL |
| `ICLaunchURL` | headless | `noErr`, as `LSOpenCFURLRef` does |
| `AudioServicesPlay…` | muted | 0 |

The `Speak…`, `MIDISend…` and `MIDIReceived…` calls are hand-written now ([`audio-midi-speech.md`](audio-midi-speech.md)): speech always renders through a tapped output, and muted runs send no MIDI to the server but loop back to the program's own virtual destinations.

## Findings

- Unknown data imports resolve to a function stub, so a guest that reads `kIOMasterPortDefault` passes the stub's bytes as a port. Passing `MACH_PORT_NULL` works; the data symbol needs a bridge. (Since bridged as a data import of 0, [`iokit-devices.md`](iokit-devices.md).)
- The generator's address check skips all-capital typedef names, so the existing `CSSM_…` entries pass `CSSM_HANDLE` (an `intptr_t`) as a 32-bit `long` and truncate host handles. The new rules follow typedef chains through such names (`carries_address`), but the older entries are unchanged.

## Regenerating

`generated_c.h` is committed and must not be regenerated without reviewing the difference. Since the host-bridge work added hand-written bridges across most frameworks, the generator's two blanket rules over-exclude:
- **emulated types:** it skips any function taking a type a hand-written bridge uses;
- **emulated headers:** it skips any non-CF function in a header that has hand-written bridges.

At `a7f44e7` a regeneration dropped 624 entries. Most were names now hand-written, which is harmless. It also dropped working forwards such as `TECCreateConverter`, `SCErrorString`, `GetMacOSStatusErrorString` and `getfsstat$INODE64`, which broke 13 tests.

A stale entry for a hand-written name costs nothing, because hand-written bridges register after the generated table and replace it. So the committed table keeps those entries. To change the table, regenerate it and restore every dropped entry that is not an exact hand-written name.

