# IOKit devices, HID, ForceFeedback, IOSurface and DiskArbitration

These are the 186 host-exported functions the generator left out because they open devices, take callbacks whose arguments need copying, carry structures with pointers, or need privileges (see [`generator.md`](generator.md)). They are hand-written in:

| File | What |
|---|---|
| `src/bridge/iokit.c` | shared helpers (`iokit.h`), `kIOMasterPortDefault`, `IOServiceClose` |
| `src/bridge/iohid.c` | `IOHIDManager…`, `IOHIDDevice…`, `IOHIDElement…`, `IOHIDValue…`, `IOHIDQueue…`, `IOHIDTransaction…` |
| `src/bridge/iokit_registry.m` | the I/O Registry: `IOServiceGetMatchingServices`, `IORegistryEntry…`, `IOObject…`, `IOIterator…`, matching notifications, and the entries the runtime adds |
| `src/bridge/hid_pads.m` | the runtime's input devices, and newer game pads, shown as one that programs know |
| `src/bridge/hid_input.m` | the mouse and the keyboard, fed from the program's events |
| `src/bridge/iohid_plugin.m` | `IOCreatePlugInInterfaceForService` for HID devices |
| `src/bridge/forcefeedback.c` | `FF…` |
| `src/bridge/iokit_more.c` | `IOServiceOpen`, `IOConnect…`, notifications and messages, power, `IOCatalogue…`, the obsolete i386-only calls, `DADiskMountWithArguments` |
| `src/bridge/iohidsystem.c` | the event system's settings: `NXOpenEventStatus`, `IOHIDGetAccelerationWithKey`, `IOHIDGetParameter`, `NXClickTime` … |
| `src/bridge/iosurface.c` | `IOSurfaceGetBaseAddress`, `IOSurfaceGetBaseAddressOfPlane` |

The runtime now links ForceFeedback.

## Devices and headless runs

A real app opens devices: the bridges forward `IOHIDManagerOpen`, `IOHIDDeviceOpen`, `IOHIDDeviceCreate`, `IOServiceOpen`, `IOServiceRequestProbe`, `FFCreateDevice` and `IOPMFindPowerManagement` to the host. In a headless run (`S32_HEADLESS`, which every test and harness run sets) they open nothing:

| Call | Headless result |
|---|---|
| `IOHIDManagerOpen` | `kIOReturnSuccess`, no device opened |
| `IOHIDDeviceOpen`, `open` of a plug-in | `kIOReturnNotPermitted`; success for the runtime's devices |
| `IOHIDDeviceCreate` on a service | NULL |
| `IOServiceOpen`, `IOServiceRequestProbe` on a service | `kIOReturnNotPermitted`, `*connect` unchanged |
| `FFCreateDevice` on a service | `FFERR_NOINTERFACE`, the reference unchanged |
| `IOPMFindPowerManagement` | `MACH_PORT_NULL` |

`MACH_PORT_NULL` services are still forwarded, so the host's own error comes back. Everything else (matching, enumeration, scheduling, properties, registry reads, notifications) is forwarded headless too. The tests match devices with a vendor and product no device has, so a manager sees no devices.

## Shared machinery (`iokit.h`)

- **Targets.** A guest callback and its context become one `struct iokit_target`, interned by the pair and never freed, so the host may call it at any time and re-registering the same pair reuses it. Every trampoline passes `target->context` as the guest's context and calls `target->function` with `cpu_call`, on whatever thread the host uses. Registering a NULL callback passes NULL and NULL to the host, which unregisters.
- **Aliases.** `iokit_alias` makes host memory addressable by the guest: it reserves a host-page-aligned range in the guest window (`gmem_reserve`) and maps the same pages there with `mach_vm_remap(copy = FALSE)`, so the guest and the host share them. The guest address keeps the host address's offset within its page. `iokit_alias_release` puts the reservation back (`PROT_NONE`) and forgets the pages. This works in both memory modes: in offset mode the guest window is the 4 GB reservation, and in identity mode it is the `__LEGACY` segment.
- **`kIOMasterPortDefault`** (and `kIOMainPortDefault`) are data imports holding `MACH_PORT_NULL`, which IOKit accepts as the default main port. Before, the unknown data import resolved to a function stub and the guest passed the stub's bytes as a port.

## IOHID

- **Objects.** Managers, devices, elements, values, queues and transactions are host CF objects behind the CF mapping. Each bridge checks its object argument's type ID; a NULL or wrong object gives `kIOReturnBadArgument`, NULL, 0 or false without calling the host (the host would crash on most of them).
- **`IOHIDManagerCreate`** used to return NULL ("no HID manager"). It now creates a host manager, with `kIOHIDManagerOptionUsePersistentProperties` removed, so the host never reads or writes the real user defaults.
- **`IOHIDManagerSaveToPropertyDomain`** is implemented on the emulated preferences: the bridge remembers every property the guest set with `IOHIDManagerSetProperty` (an associated dictionary that dies with the manager) and writes each one into the named domain with `s32_prefs_set_value`, then synchronizes. Device properties are not saved.
- **Integers.** `CFIndex` arguments are sign-extended from 32 bits; `CFIndex` results (`IOHIDValueGetIntegerValue`, logical and physical ranges, lengths, depths) are truncated to 32 bits, as the i386 framework computes them. `IOHIDElementCookie` is a 4-byte value on both sides. Timestamps are 64-bit (`edx:eax`), `IOHIDValueGetScaledValue` returns on the x87 stack, and `CFTimeInterval` timeouts are two argument words.
- **Callbacks.** `IOHIDCallback`, `IOHIDValueCallback`, `IOHIDDeviceCallback` and `IOHIDValueMultipleCallback` pass the sender, value, device or dictionary as borrowed CF handles. `IOHIDReportCallback` passes the report pointer as it is when the buffer is guest memory (the buffer the guest registered with `IOHIDDeviceRegisterInputReportCallback`, or passed to `Get`/`SetReportWithCallback`), and otherwise copies it into guest memory for the call (the manager's per-device report buffers); the length is truncated to 32 bits.
- **One-shot calls.** `IOHIDDeviceGetReportWithCallback`, `GetValueWithCallback` and `CopyValueMultipleWithCallback` write a length, value or dictionary that the host may fill in after returning, so the host gets cells in a heap record shared by the call and its callback (two references; a failing call drops the callback's). The other `…WithCallback` calls use targets.
- **`IOHIDDeviceGetReportWithCallback` with a NULL callback** calls `IOHIDDeviceGetReport`: the 10.6 header allows NULL there, the host header declares the callback non-null. The timeout is lost in that case.
- **`IOHIDValueGetBytePtr`.** A value made with `IOHIDValueCreateWithBytesNoCopy` over guest memory returns the guest's own pointer. Otherwise the bytes are copied into guest memory once per value with `cf_guest_copy`, which frees the copy when the value dies.
- **Run loops.** `…ScheduleWithRunLoop`/`…UnscheduleFromRunLoop` pass the host run loop and mode. `IOHIDTransactionScheduleWithRunLoop` is deprecated on the host but still forwarded.

### Game pads

Programs of that time know game pads by vendor and product, from tables that end around 2014. Feral's games are an example: their launcher reads a property list per pad (`InputDevices`), and a pad without one is attached and named, but every value it sends is dropped. Newer pads worked in them no better on a real Mac.

`src/bridge/hid_pads.m` therefore shows newer pads to every program as the wired Xbox 360 controller of the 360Controller driver, which was how Macs had an Xbox pad then: vendor `0x045e`, product `0x028e`, "©Microsoft Corporation", "Controller", no version number, the driver's elements (sticks from -32768 to 32767 with up and left negative, triggers from 0 to 255, 15 buttons) and its 20-byte reports.

| Pad | Vendor and product |
|---|---|
| Xbox Wireless Controller and Elite Series 2 over Bluetooth | `045e`: `02e0`, `02fd`, `0b05`, `0b0c`, `0b13`, `0b20`, `0b21`, `0b22` |
| DualShock 4 (second version) and its USB adapter, DualSense, DualSense Edge | `054c`: `09cc`, `0ba0`, `0ce6`, `0df2` |

- Every other device goes to the program as it is.
- Games number buttons and axes by the place of their elements, and each counts differently: Feral's LEGO games take every element of one bit, Unity's every button element, SDL 1.2 the button page. `read_layout` therefore makes the elements that IOHIDFamily of 10.6 makes of a descriptor, with the same cookies: all collections, then buttons and arrays, then other values. Lists go through the collections from the outside in, those inside a collection before its other elements. The changed values of one report come in the opposite order, from the last cookie to the first: the sticks before the buttons, and a mouse's movement before its button.
- The two constant bytes in front of the driver's buttons have usages, so they are five more button elements, which never change. Without them the LEGO games took A for a shoulder button. `hid_pad_numbers` checks all three ways of counting.
- The host's device is left out of the program's managers and of the I/O Registry while the translated pad is there. Output reports are refused (`kIOReturnUnsupported`), so there is no rumble.
- The runtime opens the pad itself and reads its raw reports on a separate thread, using the pad's report descriptor. Sony's pads change to a longer report over Bluetooth once a host asks for it (`0x31`, or `0x11` for the DualShock 4). The descriptor calls that vendor data, so its layout is written out in `decode_full`.
- As in IOKit, each manager has different `IOHIDDevice` objects for the same pad, and a pad that comes back is a new one. Closing or unscheduling a manager takes it and its devices off the run loop, also a device that the program scheduled itself, so no callback comes afterwards. Values go only to devices that are open. A manager ends when the program releases it, after it has reported the pads it began with.
- Values wait in a queue of each device or `IOHIDQueue` until its run loop runs. A program that does not look for long loses steps in between, never the last state of a button.
- Buttons without a counterpart, such as Share and the touchpad, do nothing.
- A program that knows a newer pad itself, as some versions of SDL 2 do, sees the Xbox 360 controller too.
- Managers, the I/O Registry, an `IOHIDDevice` made from its service and a plug-in interface all show the same translated pad.
- A program that asks to seize a translated pad, or a manager's devices with one among them, gets them without that, because the runtime could no longer read the pad.
- If macOS does not let the runtime open the pad, for example because another program has seized it, the log says so.
- The log names each pad by vendor and product: whether it is translated or shown as it is, when a translated one goes away, and that a first button came from it, not which one.
- In Control Setup, LEGO The Hobbit takes a button only from the pad or keyboard that the player began with, and waits for good while a pad listed before that one seems to hold something. Triggers that rest at the end of Z and Rz seem held, except on the Xbox 360 controllers it knows. `hid_pad_rest` checks that translated pads hold nothing at rest.
- `S32_PADS=real` turns all of this off. In a headless run no connected pad is opened or translated.

No pad was connected when this was written: the layouts come from published descriptors, and the tests use pads made of them (`S32_TEST_PADS`).

### Mice and keyboards

macOS 10.15 and later give the values of mice and keyboards only to programs with the Input Monitoring permission, and IOKit asks the person for it as soon as a program opens one, looks at its elements or asks what it conforms to. 10.6 had none of that. So programs never see the Mac's mice, keyboards and trackpads. `src/bridge/hid_input.m` gives them one mouse and one keyboard instead, with the permission or without it: an "Apple Optical USB Mouse" (`05ac:0304`: 8 buttons, movement, wheel, sideways wheel) and an "Apple Keyboard" (`05ac:0220`: a boot keyboard's report, followed by a bit for each key, and five lights).

- Both report what the program's events say, as the program takes them, so they are silent while another program is in front, and keys the system keeps, such as the Tab of Command-Tab, never arrive.
- A program that reads the devices and doesn't take its events for 60 ms gets the buttons, keys and pointer as macOS gives them for the login session, which needs no permission. What such a read reports is noted for each key, button and direction, and the events that bring the same later are left out. So a slow picture loses nothing: clicks and steps that no read saw come with their events.
- A pointer that the program moves itself (`CGWarpMouseCursorPosition`) is no movement of the mouse. Reads without events take the jump off, and the first event after a warp, whose delta includes the jump, counts from where the program put the pointer.
- Managers, `IOHIDDevice`, queues, transactions, the I/O Registry and the plug-in interfaces all work on them. Values wait in queues as they do for pads.
- The lights keep what a program sets and change nothing on the real keyboard.
- `IOHIDManagerOpen` on the host opens every device of the manager. It is called only if the manager looks for nothing but joysticks, game pads and multi-axis controllers. Otherwise the host's manager stays closed, and the devices that programs see are opened one by one.
- A device is left out if the host marks it with `RequiresTCCAuthorization`, unless it is a joystick or game pad too.

### The I/O Registry

`src/bridge/iokit_registry.m` adds entries to the host's registry. Their names look like ports but lie in a range the kernel doesn't use, and every function that takes an entry, an iterator or a notification checks for them first.

- Each of the runtime's input devices has three: a HID service (`IOUSBHIDDriver`) whose `Elements` are nested as programs of that time read them, its `IOUSBInterface`, and the `IOUSBDevice` with the names and numbers that Apple's HID samples take from there.
- A matching dictionary for a HID class gives the runtime's devices first, then the host's without mice, keyboards and translated pads. Every other dictionary goes to the host unchanged.
- `IOServiceAddMatchingNotification` and `IOServiceAddInterestNotification` work for a pad that comes or goes. The runtime sends the messages that the kernel would to the program's notification port. So the calls come where the program listens to it (a run loop, a thread, `IODispatchCalloutFromMessage`), wait while it doesn't, and end when it destroys the port.
- There are names for about a million iterators and notifications at once. A program that never releases any gets `kIOReturnNoResources` after that.
- The display has one too, and above it a graphics card of 2011 with 1 GB of memory, for programs that look there for the card's maker and memory. `S32_GPU_VENDOR=none` leaves them out.

### The plug-in interfaces

`IOCreatePlugInInterfaceForService` makes the tables of `IOHIDLibObsolete.h` for `kIOHIDDeviceUserClientTypeID`: the device interface (its first three versions), its queues and its output transactions. Other plug-in types return `kIOReturnUnsupported`.

- For the runtime's devices everything works without the host: values, queues, reports with `setInterruptReportHandlerCallback`, the removal callback, event sources, and ports, which get a message without content when something waits. Other devices are the host's `IOHIDDevice` and `IOHIDQueue`, and `createAsyncPort` is unsupported there.
- A queue outlives the program's last `Release` of its device, and `createAsyncEventSource` gives the caller a reference to the source.
- A program that finds a mouse or a keyboard of the Mac by going through the whole registry gets the runtime's in its place.

## Event system settings

Games read the mouse acceleration, turn it off while they run and put it back. Reading is forwarded to the host's event system (`NXOpenEventStatus` opens it, headless too, as it only reads). Setting is kept for the guest alone: the values are shared by every program on the Mac, and a game that crashed would leave the user's mouse changed. So a guest reads back what it set, but its mouse deltas keep the user's own acceleration. `IOHIDPostEvent` is refused with `kIOReturnNotPermitted`, because the host would ask the user for permission to control the Mac.

`IOMasterPort` gives the host's real port, never `MACH_PORT_NULL`: programs check it for zero.

## ForceFeedback

- Device and effect references are opaque handles (`handle_for_opaque`); `FFReleaseDevice` and `FFDeviceReleaseEffect` drop them.
- `FFCAPABILITIES`, `FFENVELOPE`, the constant, ramp, periodic and condition parameters, `FFState`, the status flags and the property values have the same layout on both sides and pass as guest pointers. `IOByteCount` is zero-extended.
- **`FFEFFECT`** (56 bytes on i386, 80 on the host) is converted field by field. Its pointers (`rgdwAxes`, `rglDirection`, `lpEnvelope`, `lpvTypeSpecificParams`) point at identical arrays and structures in guest memory and pass as host addresses of them; on the way back, a pointer the host cleared (an effect without an envelope) is cleared for the guest. `dwSize` becomes the host's size: 56 maps to `sizeof(FFEFFECT)`, 52 (the structure without `dwStartDelay`) to its offset, anything else to 0, which the host rejects as it would.
- **`FFCUSTOMFORCE`** holds a pointer (16 bytes on i386, 24 on the host). Which parameter structure an effect uses depends on its type, so `FFDeviceCreateEffect` records whether each effect is a custom force, and `FFEffectSetParameters`/`GetParameters` convert its parameters (and `cbTypeSpecificParams`, 16 ↔ 24).
- **`FFEFFESCAPE`** (24 ↔ 40 bytes) is converted both ways; `cbOutBuffer` comes back.
- `FFDeviceCreateEffect` writes the effect reference even on failure, as the host does (NULL).

## IOServiceOpen and IOConnect

- Scalar arrays (`uint64_t`) and `uint32_t` counts are identical and pass as guest pointers; `size_t` structure sizes are 4 bytes in the guest and are converted in and out.
- **Async calls.** The guest fills `reference[kIOAsyncCalloutFuncIndex]` and `[kIOAsyncCalloutRefconIndex]` with a guest function and refcon. The bridge copies the reference array (at most `kOSAsyncRef64Count` entries) and replaces those two with a host trampoline and a target, so when the completion message is dispatched (`IODispatchCalloutFromMessage`, or a notification port's run loop source) the host calls the trampoline, which calls the guest's `IOAsyncCallback` with its arguments truncated to 32-bit words in guest memory. The guest's array is not changed.
- **`IOConnectTrap0`–`6`** zero-extend their `uintptr_t` arguments. A trap that takes a pointer cannot work in offset mode (the arm64 build): the kernel sees a 32-bit guest address, which is unmapped low memory in the host's address space, so the trap fails instead of reaching the guest's data. Under identity mapping (the x86_64 build) guest addresses are host addresses and such traps work.
- **`IOConnectMapMemory`/`64`** map with `kIOMapAnywhere` on the host and alias the mapping into the guest window; without `kIOMapAnywhere` the guest's address is used and must be free and have the host mapping's page offset (`kIOReturnNoSpace` otherwise). Only `mach_task_self()` can be mapped into (`kIOReturnBadArgument` otherwise), and a 64-bit address above 4 GB is `kIOReturnNoSpace`. `IOConnectUnmapMemory`/`64` unmap the host mapping and the alias; `IOServiceClose` releases the aliases of that connection. An address the bridge did not map is forwarded, so the host's error comes back. Freeing an alias with `vm_deallocate` instead releases it like any guest mapping, which in offset mode clears the shared pages first.
- `IOConnectSetNotificationPort` and `IOServiceAddNotification` zero-extend their `uintptr_t` references; `OSGetNotificationFromMessage` truncates the reference back, and gives the content pointer as a guest address when the message is in guest memory (NULL otherwise). `IODispatchCalloutFromMessage` takes the guest's message and its notification port handle.
- **Interest callbacks** (`IOServiceAddInterestNotification`, `IORegisterApp`) pass the message argument truncated to 32 bits, as `IORegisterForSystemPower` does; a message argument that points at host data reaches the guest truncated.
- **`IOCatalogueGetData`** is a read and is forwarded; a buffer it returns is copied into guest pages (`gmem_map`) that the guest frees with `vm_deallocate`. The host answers `KERN_INVALID_ADDRESS` (1) to a non-root caller.
- **`IOPMGetAggressiveness`** is a read and is forwarded; `unsigned long` is converted, and the value is written back even on failure, as the host does.
- **Obsolete i386-only calls** that the host headers no longer declare are implemented on the 64-bit API rather than looked up: `IORegistryDisposeEnumerator` releases the enumerator and returns `KERN_SUCCESS`; `IOCompatibiltyNumber` writes 1 and returns `KERN_SUCCESS`, the host's recorded answer for every connection.

## IOSurface base addresses

`IOSurfaceGetBaseAddress` returns host memory above 4 GB. The bridge aliases the surface's memory (its allocation size from the base address) into the guest window the first time the guest asks, and keeps the alias in an associated object on the surface, so it is released when the surface dies. `IOSurfaceGetBaseAddressOfPlane` is the alias plus the plane's offset; a plane outside the surface is NULL. Because the pages are shared, writes are visible both ways at once, with or without `IOSurfaceLock`, and no copy is made. The alternative, a guest shadow copied on Lock and Unlock like `corevideo.c`'s pixel-buffer mirrors, was not chosen: it costs a copy per lock, breaks for code that keeps the base address across locks and for surfaces shared with another process, and gives the same address no stronger guarantee. If the alias cannot be made the result is NULL with a warning. If the host's base address changes, a new alias replaces the old one.

## DiskArbitration

`DADiskMountWithArguments` converts the NULL-terminated guest array of `CFStringRef` (at most 64) and calls the guest's `DADiskMountCallback` with the disk as a CF handle and the dissenter as an opaque handle, as the generated `DADiskMount` does, so the generated `DADissenterGetStatus` reads it.

## Documented failures

| Function | Result | Why |
|---|---|---|
| `IOCatalogueSendData`, `IOCatalogueTerminate`, `IOCatalogueReset`, `IOCatalogueModuleLoaded` | `kIOReturnNotPrivileged` | they load, unload or reset kernel drivers and need root |
| `IOPMSetAggressiveness` | `kIOReturnNotPrivileged` | it changes machine-wide power settings and needs root |
| `IOPMSleepSystem` | `kIOReturnNotPrivileged` | it puts the whole machine to sleep |
| `IOPMSchedulePowerEvent`, `IOPMCancelScheduledPowerEvent` | `kIOReturnNotPrivileged` | they schedule machine-wide wake and power events and need root |
| `IORegistryEntrySetCFProperty`, `IORegistryEntrySetCFProperties` | `kIOReturnNotPrivileged` | drivers that accept property sets from user space change machine-wide state (HID parameters, displays, power); the user-client form, `IOConnectSetCFProperty`, is forwarded |

Outputs are left unchanged and the host is not called.

## Tests

`tests/guest/iokit_hid.c` and its relatives (`iokit_hid_utilities.c` does what Apple's HID samples do, `iokit_hid_late.m` reads before it takes its events), `hid_pad_translated.c`, `hid_pad_closed.c`, `hid_pad_registry.c`, `hid_pad_ports.c`, `hid_pad_real.c`, `iokit_ff.c`, `iokit_connect.c` and `iokit_surface.c`. Forwarded results come from the same calls made natively (the non-i386 parts of `iokit_connect.c` and `iokit_surface.c` compile and run natively unchanged). No test opens a device, mounts, or changes a setting: HID managers find only the runtime's devices or open nothing, IOKit connections are `MACH_PORT_NULL`, and FF calls use a NULL device or no service.

Runtime-private test entry points call the trampolines with host-made arguments, or stand in for a device, since no host call reaches them without one:

| Entry point | Exercises |
|---|---|
| `s32_iohid_test_callback(kind, fn, ctx, sender, item, result, report, length)` | the five HID trampolines; kind 4 passes the guest's report buffer, kind 5 a host copy |
| `s32_iohid_test_report(pad, report, length)` | a raw report from a test pad (`S32_TEST_PADS`) |
| `s32_iohid_test_connect(pad, connected)` | a test pad disconnected or connected again |
| `s32_ff_test_convert(kind, structure, text, size)` | `FFEFFECT` in and out (kind 1 as a custom force) and `FFEFFESCAPE` (kind 2), describing the host structure |
| `s32_iokit_test_callout(kind, fn, ctx, a, b, c)` | the async reference rewrite and its `IOAsyncCallback` trampoline, the interest trampoline, and the DiskArbitration mount trampoline |

Not run, since they need a device, a user client or a mount: opened managers and devices with real input, queues and transactions on a device, FF effects on a device, `IOConnectMapMemory` aliases of a real user client (the alias code is the IOSurface one), traps on a real connection, `IORegisterApp`, `IOPMFindPowerManagement` outside headless runs, and `DADiskMountWithArguments`.

## Findings

- On the host, `IOHIDElementCreateWithDictionary` ignores the dictionary's element attributes: cookie, usage, ranges and sizes read 0, `IsArray` and `HasPreferredState` read true, and values made on such an element have length 0 and integer value 0.
- The host declares `IOHIDDeviceGetReportWithCallback`'s callback and `IOHIDQueueRegisterValueAvailableCallback`'s callback non-null; the 10.6 headers do not.
- `IOMapMemory` in `mach_rest.c` reserved its alias with 4 KB alignment. With 16 KB host pages, `mach_vm_remap` with `VM_FLAGS_FIXED` rounded such a target down, below the reserved range. It now shares `IOConnectMapMemory`'s `map_connect` in `iokit_more.c`, keeping long-tail.md's results for a null connection and missing outputs; `IOConnectUnmapMemory` releases its mappings.

- On x86_64 hosts (and Rosetta) the host's `IOHIDValue` timestamps differ from arm64's: a value created with 123456789012 reads back 123456789000, and one created with 77 reads back 41, the same on every run and both x86_64 backends. arm64 returns them exactly. `tests/guest/iokit_hid.x86_64.expected` records the x86_64 host's answers.
