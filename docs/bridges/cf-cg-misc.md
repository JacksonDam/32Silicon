# CoreFoundation, CoreGraphics, CoreText, CoreServices and OpenGL leftovers

This page covers the 360 host-exported functions the C bridge generator left out of CoreFoundation, CoreGraphics, CoreText, CoreVideo, CoreServices, SystemConfiguration, OpenGL and AGL (the `p2-cf-cg-misc` list, census at `237dbdc`). Each section gives the conversions, the rules for emulated objects and the documented failures. `src/bridge/cfm.c` registers every file below after the rest of the runtime, so these bridges replace generated or older entries of the same name.

## CoreFoundation (`src/bridge/cf_more.c`, `src/bridge/cf_collections.c`)

### Bags and binary heaps

`CFBag` and `CFBinaryHeap` join the callback machinery `cf_collections.c` already has for arrays, dictionaries and sets.

- **Standard callbacks.** `kCFTypeBagCallBacks`, `kCFCopyStringBagCallBacks` and `kCFStringBinaryHeapCallBacks` are new guest data symbols, filled with the runtime's retain, release, `CFCopyDescription`, `CFEqual`, `CFHash` and `CFStringCompare` stubs. Passing one of them by address gives a collection of CF objects, which the host stores as host objects.
- **Guest callbacks.** Any other set makes the collection store the guest's 32-bit values unchanged. Its allocator is the marker allocator of a callback slot (the same 64 slots arrays and sets use), so later calls find the callbacks from the collection itself. `CreateCopy` and `CreateMutableCopy` are registered by hand for bags and heaps, as for sets, so a copy keeps its slot.
- **Heap ordering.** A guest `compare` gets the two guest values and the guest's compare-context `info`. The host CF calls neither the compare context's `retain` nor its `release` (native probe: neither is called by `CFBinaryHeapCreate`, `CreateCopy` or the last `CFRelease`), so the bridge passes the host a record that forwards any such call and lives for the rest of the run.

### Calendar varargs

`CFCalendarComposeAbsoluteTime`, `DecomposeAbsoluteTime`, `AddComponents` and `GetComponentDifference` take one variadic argument per character of the component description. The bridge reads that many guest words: `int`s for compose and add, `int *`s for the others, which point straight into guest memory since `int` is 4 bytes on both sides. It calls the host with 16 variadic arguments; the host reads only as many as the description names. A description longer than 16 characters returns false.

### Trees, tokenizer and plug-ins

- **`CFTreeGetChildren`** fills the guest's array with the children's handles, `CFTreeGetChildCount` of them. `CFTreeApplyFunctionToChildren` and `CFTreeSortChildren` call the guest function with child handles and the guest context.
- **`CFStringTokenizerGetCurrentSubTokens`** fills a host `CFRange` array of `maxRangeLength` and writes the returned ranges, at most `maxRangeLength`, as 8-byte guest ranges.
- **Factory functions.** `CFPlugInRegisterFactoryFunction` registers one of 32 host trampolines, one per distinct guest factory function, so the host's own factory and type tables know the factory. `CFPlugInInstanceCreate` returns what the guest factory returned.
- **Loading and unloading bundles.** `CFBundleUnloadExecutable` unloads an i386 bundle, and so does the last `CFRelease` of a bundle that is no plug-in with factories, as in the CoreFoundation of Mac OS X 10.4 to 10.10. (Today's macOS keeps every bundle.) A dylib is unloaded this way only for programs linked for 10.5 or later. `NSBundle` loads the i386 bundles of a program with the same loader, posts `NSBundleDidLoadNotification` with their classes, and finds their classes by name. Libraries with Objective-C classes stay loaded.
- **Factories in plug-in bundles.** For a factory the guest did not register by function, the host finds the factory's function by name in the bundle's executable, which is i386 and cannot load on the host. When the host returns nothing, the bridge looks for the factory's UUID in the `CFPlugInFactories` dictionary of every bundle the host knows, and calls the guest's `CFBundleGetFunctionPointerForName`, which loads the bundle into the guest. The guest factory is then called. A host plug-in's instance (a host `IUnknown`) is released and the guest gets NULL, since i386 code cannot call its host interface.
- **Instances with data.** `CFPlugInInstanceCreateWithInstanceDataSize` gives the host instance a small record as its instance data; the guest's data is a separate zeroed guest block of the requested size, which `CFPlugInInstanceGetInstanceData` returns. The host's deallocate and get-interface calls reach the guest functions through the record; the function table the guest stores is passed through as its guest address.

### XML nodes and parsers

- **Info structures.** `CFXMLNodeCreate` converts the type's structure from the i386 layout (4-byte objects and `CFIndex`es) to the host's, with the attribute array of an attribute-list declaration converted element by element. `CFXMLNodeGetInfoPtr` converts it back into a guest copy owned by the node (`cf_guest_copy`, freed when the node is), so the pointer stays valid for the node's life as the header promises.
- **Parsers.** `CFXMLParserCreate` and `CFXMLParserCreateWithDataFromURL` give the host a record as the context `info`. The record holds the guest's callbacks and context; the guest context's `retain` runs once at creation and its `release` when the host releases the record. The five parser callbacks call the guest with handles for the parser and nodes and the guest's own `void *` structures, which pass through as 32-bit values. `resolveExternalEntity` gets a temporary 8-byte guest `CFXMLExternalID`. `CFXMLParserGetCallBacks`, `CFXMLParserGetContext` and `CFXMLParserGetDocument` return the guest's values.

### Mach ports, message ports and run loop blocks

- **`CFMachPortCreate` and `CFMachPortCreateWithPort`** give the host a record as the context `info`. The host retains it once; the guest's `retain` runs then, and its `release` when the host releases the record. The callout gets a guest copy of the message, `size` bytes, for the duration of the call. When `CreateWithPort` returns an existing port, the record is not used and `*shouldFreeInfo` is true.
- **Contexts.** `CFMachPortGetContext` returns the guest's own context. The documentation says the call returns the context the port was created with; the host returns the `info` pointer with NULL `retain` and `release`, so the test checks only `info`. `CFMachPortSetInvalidationCallBack` and `GetInvalidationCallBack` keep the guest function in the record, and the host calls a trampoline with the guest `info`.
- **`CFMessagePortSetDispatchQueue`** passes the host queue behind the guest's dispatch handle (`dispatch.c` now exports `s32_dispatch_queue_host`).
- **`CFRunLoopPerformBlock`** copies the guest block with the guest's `_Block_copy` and schedules a host block that invokes it on the run loop's thread and releases it.

### User notifications

- **Window sessions** forward to the host, which shows the notification.
- **Headless runs** never show one. `CFUserNotificationCreate` answers at once, as `CFUserNotificationDisplayAlert` already did, from `S32_PANEL_ANSWERS` when it holds an answer (`ok` is the default button, `cancel` cancels; any other answer is cancel with a warning). Without an answer it takes the default button, or cancel when `kCFUserNotificationNoDefaultButtonFlag` is set. The header and message are recorded with `s32_record_alert` and logged with the decision.
- **The headless object** is a placeholder CF object (an empty dictionary) the bridge recognises. `ReceiveResponse` returns the decided response at once; `Update` succeeds; `Cancel` turns the response into `kCFUserNotificationCancelResponse`; `GetResponseValue` and `GetResponseDictionary` are NULL; `CreateRunLoopSource` gives a signalled version 0 source that calls the guest callout with the response. Its `CFGetTypeID` is the dictionary type, not `CFUserNotificationGetTypeID()`.

### Tests

`tests/guest/cf_more.c` covers every function above. Its expected output is the program built natively for arm64, except the three notification lines: natively they would show a notification, so the native build prints the documented headless answers.

## Sockets, streams, CFNetwork clients and SystemConfiguration (`src/bridge/cf_net.c`, `src/bridge/cf_stream.c`)

### Contexts and callbacks

- **Client contexts.** `CFHostSetClient`, `CFNetServiceSetClient`, `CFNetServiceBrowserCreate` and `CFNetServiceMonitorCreate` give the host a record as the `CFStreamClientContext` `info`. The guest's `retain` runs when the host first retains it, its `release` when the host releases it for the last time. A callback's `CFStreamError *` reaches the guest as an 8-byte guest copy, written back afterwards.
- **`CFSocketCreate`, `CreateWithNative`, `CreateWithSocketSignature` and `CreateConnectedToSocketSignature`** do the same for `CFSocketContext`, and `CFSocketGetContext` returns the guest's context. The callout's `data` depends on the callback type: a `CFData` handle for data callbacks, a guest copy of the native handle for accept callbacks, a guest copy of the error code (or NULL) for connect callbacks, NULL otherwise.
- **`CFSocketSignature`** is 16 bytes on i386 (three `SInt32`s and the address) and 24 on the host; it is converted both ways, the address through the CF mapping.

### No network without permission

Under `S32_NO_NETWORK` only loopback destinations are used, as `cf_stream.c` and `net_more.c` already do:
- `CFSocketCreateConnectedToSocketSignature` to a non-loopback address returns NULL, and `CFSocketConnectToAddress` and `CFSocketSendData` (registered by hand for this) return `kCFSocketError`;
- the name registry calls (`CFSocketRegisterValue`, `CopyRegisteredValue`, `RegisterSocketSignature`, `CopyRegisteredSocketSignature`, `Unregister`) return `kCFSocketError` for a non-loopback name server; the default server is the local one;
- `CFStreamCreatePairWithSocketToHost`, `CFStreamCreatePairWithSocketToCFHost` and `CFStreamCreatePairWithPeerSocketSignature` create their streams, and mark them refused when the destination is not loopback (a `CFHost` counts as loopback when one of its names or resolved addresses is), so opening them fails with `EACCES` as `cf_stream.c`'s other refused streams do;
- reachability objects for other names or addresses report no flags and true from `SCNetworkReachabilityGetFlags`, and scheduling them succeeds without asking the host, so nothing is resolved; `SCNetworkCheckReachabilityByName` and `ByAddress` answer the same way;
- `SCNetworkConnectionStart` and `Stop` fail with `kSCStatusAccessError`, since they bring a connection up or down for the whole machine;
- `WSMethodInvocationInvoke` on an invocation created for another host returns a fault result shaped like the host's own network fault (probed with a refused loopback connection): `kWSFaultString` is `kWSNetworkStreamFaultString`, `kWSFaultCode` is `errWSTransportError`, `kWSFaultExtra` holds the stream error domain (POSIX), error (`EACCES`) and message, and the private `/kWSResultIsFault` key is true, which is what the host's `WSMethodResultIsFault` reads. `WSMethodInvocationCreate` is registered by hand to remember each invocation's URL.

### Servers that no longer answer (`src/bridge/silent_servers.m`)

A program from 2008 may ask a server at every start whose address drops every packet today. The request then runs into its timeout, and the program waits for that (Doom 3: 15 seconds of black picture). For each server that Foundation loads something from over `http` or `https`, the runtime tries one connection beside the request. A server that stays silent for 5 seconds is noted in `~/Library/Caches/32Silicon/silent-servers.plist`. In later starts its requests get 1.5 seconds and then end with `NSURLErrorTimedOut`, which is what they ended with before. Any answer, also a refused connection, removes the server from the list. Without a network and behind a proxy nothing is noted or cut short. Test: `url_silent_server`.

### SystemConfiguration

- **`SCDynamicStoreKeyCreate`** formats its variadic arguments with the runtime's CF formatter.
- **Dispatch queues.** `SCDynamicStoreSetDispatchQueue`, `SCNetworkConnectionSetDispatchQueue`, `SCNetworkReachabilitySetDispatchQueue` and `SCPreferencesSetDispatchQueue` pass the host queue behind the guest's handle; the callbacks the guest set with the generated calls then run on libdispatch threads, which become guest threads.
- **Preferences.** `SCPreferencesCreate` and `CreateWithAuthorization` are registered by hand to note whether the preferences are a private file (an absolute path outside `/Library/Preferences/SystemConfiguration/`). `Lock`, `Unlock`, `CommitChanges` and `ApplyChanges` are forwarded for private files and are documented failures for the system's preferences. `SetComputerName` and `SetLocalHostName` change only the preferences object and are forwarded; nothing reaches the system until a commit, which is refused. The host itself refuses to lock or commit a private file in the scratch directory (native probe), and the test records that.
- **`SCError`.** The documented failures set `kSCStatusAccessError` (1003). `SCError` is registered by hand: it returns that code until the host's own error changes.

### Documented failures

| Function | Result | Reason |
|---|---|---|
| `SCDynamicStoreSetValue`, `AddValue`, `RemoveValue`, `NotifyValue`, `SetMultiple` | false, `kSCStatusAccessError` | write the system's dynamic store, which needs root or a write entitlement |
| `SCNetworkInterfaceSetMTU`, `SetMediaOptions`, `ForceConfigurationRefresh`, `RefreshConfiguration` | false, `kSCStatusAccessError` | change a network interface for the whole machine; need privileges |
| `SCPreferencesLock`, `Unlock`, `CommitChanges`, `ApplyChanges` on the system preferences | false, `kSCStatusAccessError` | write or apply the machine's network configuration; need privileges |
| `CSIdentityCommit` | false, `kCSIdentityPermissionErr` in `kCSIdentityErrorDomain` | changes the user and group database; needs an administrator |
| `CSIdentityCommitAsynchronously` | false | the same |

`SCNetworkConnectionStart` and `Stop` are refused only under `S32_NO_NETWORK`, and forwarded otherwise.

### Host UI

`CFNetDiagnosticDiagnoseProblemInteractively` is forwarded in window sessions. Headless, it records the request and returns `kCFNetDiagnosticNoErr` without showing the window.

### Tests

`tests/guest/cf_net.c` makes loopback connections only: a listening `CFSocket` with accept and data callbacks, a connected socket from a signature, the registry against the local name server, the stream pairs, the CFNetwork clients (no searches, which would multicast), keys, reachability, private preferences in `$TMPDIR` and the queues. The expected output is the native arm64 run. The refusals (non-loopback destinations, machine-wide writes, `CSIdentityCommit`, the diagnostics window) are not run natively; their lines are this page's documented answers.

## CoreGraphics (`src/bridge/cg_extra.c`)

### Component arrays

CGFloat is a 4-byte float on i386 and a double on the host; arrays are converted element by element, with their length taken from where the documentation puts it:
- `CGColorCreate`: the colour space's components plus alpha;
- `CGColorCreateWithPattern`: the pattern space's base space components plus alpha, or alpha alone for a colored pattern;
- `CGGradientCreateWithColors`: one location per colour in the array;
- `CGImageCreateWithMaskingColors`: two per colour component of the image's space;
- `CGContextSetStrokeColor`, `CGContextSetFillPattern` and `CGContextSetStrokePattern`: the context's current colour space decides the count and no call returns it, so, as the existing `CGContextSetFillColor` does, the bridge reads up to 32 mapped floats and the host uses as many as it needs.

`CGImageGetDecode` returns a guest copy of the decode array, two floats per component (plus alpha), owned by the image and freed with it.

### Images in a program's memory

An image made with `CGDataProviderCreateWithData` shows what its memory holds whenever it is drawn, so a game can make one image of its picture and draw it after each change. AppKit may draw later, or after the program freed that memory. `image_data.m` therefore gives the host a copy, compares the rows to be drawn with the program's memory at each draw (all rows once the context casts shadows), and makes a new copy when they differ. Large pixels in the format and colour space of a bitmap context are drawn from the program's memory directly. Carbon views, segments and the Dock tile draw through the same function, `s32_draw_image`.

A copy has the provider of its image. A part has one that covers the image's rows from the part's first pixel to its last, and reading it gives what the memory holds then.

Current macOS makes no image from a provider that is smaller than its image. Scrabble gives a size that counts pixels instead of bytes, so 32Silicon looks at the memory itself: what is there is shown, the rest stays empty.

### Callbacks

- **Data consumers and providers.** `CGDataConsumerCreate`, `CGDataProviderCreateDirect` and `CGDataProviderCreateSequential` give the host a record holding the guest `info` and callbacks. Bytes the host hands over or asks for pass through a guest buffer of the requested size; `off_t` positions and skips are two words. A direct provider's `getBytePointer` returns guest memory, which the host reads in place. The release callback runs when the host releases the record.
- **Functions.** `CGFunctionCreate` converts the domain and range arrays. `evaluate` gets guest float arrays of the domain and range dimensions, and the outputs are converted back.
- **Patterns.** `CGPatternCreate` converts the bounds, matrix and steps; `drawPattern` gets the context's handle.
- **PostScript conversion.** `CGPSConverterCreate` forwards all seven callbacks.
- **Path elements.** `CGPathApply` builds an 8-byte guest `CGPathElement` and its points (one, two, three or none, by type) as floats for each call.
- **Bitmap contexts with data.** `CGBitmapContextCreateWithData` passes the guest's buffer to the host and calls the guest's release callback with the guest's `releaseInfo` and buffer when the host releases the context. Without a buffer, the bridge allocates one in guest memory (as `CGBitmapContextCreate` does), so `CGBitmapContextGetData` can return it, and frees it on release instead of calling the guest.

### PDF objects

PDF arrays, dictionaries, scanners, strings, objects and streams are opaque handles, as the generated `CGPDF…` bridges make them. Names (`CGPDFArrayGetName`, `CGPDFDictionaryGetName`, `CGPDFScannerPopName`, names from `CGPDFObjectGetValue`) and `CGPDFStringGetBytePtr` return guest copies, kept per host pointer for the rest of the run, since the host's own strings live as long as their document and no call reports when it goes. A copy is refreshed if the host's bytes at that address change. `CGPDFObjectGetValue` converts by type: `CGPDFInteger` to a 4-byte `long`, `CGPDFReal` to a float, booleans as a byte, and strings, arrays, dictionaries and streams to handles.

### Events

- **`CGEventPostToPSN`** does nothing headless. In window sessions it posts to the host process; `{0, kCurrentProcess}` becomes the host's own serial number.
- **`CGEventTapCreateForPSN`** returns NULL headless, as the generated `CGEventTapCreate` does. In window sessions it creates the tap with a callback trampoline; the proxy reaches the guest as a handle.
- **`CGGetEventTapList`** converts each `CGEventTapInformation` from the host's 48-byte layout to the i386 one, 44 bytes, where the 64-bit event mask is 4-byte aligned.

### Screen refreshes

Headless runs have no screen. The refresh and move callbacks are registered and never called, and `CGWaitForScreenRefreshRects` and `CGWaitForScreenUpdateRects` return at once with no rectangles (a refresh operation, a zero move). In window sessions they are forwarded, and the host's rectangles are converted to the emulated display's coordinates (`s32_display_to_guest`) in guest arrays, which `CGReleaseScreenRefreshRects` frees.

### Display configuration

Mode changes never reach the host display. The configuration calls act on the emulated display of `cgdisplay.m`, which `carbon_displays.m` and the Display Manager also show, through `s32_display_switch`:
- **`CGBeginDisplayConfiguration`** returns a handle to a pending configuration.
- **`CGConfigureDisplayMode`** takes a mode dictionary (`Width`, `Height`, `BitsPerPixel`, as `CGDisplayAvailableModes` and `CGDisplayBestModeForParameters` return them); **`CGConfigureDisplayWithDisplayMode`** takes a `CGDisplayModeRef` (width, height and a 16- or 32-bit pixel encoding). Either is applied only by `CGCompleteDisplayConfiguration`; any option, `kCGConfigurePermanently` included, lasts only for the run. `CGCancelDisplayConfiguration` drops it.
- **`CGDisplaySetDisplayMode`** applies a `CGDisplayModeRef` at once. A NULL or non-mode argument is `kCGErrorIllegalArgument`.
- **`CGRestorePermanentDisplayConfiguration`** returns the emulated display to the native size, as releasing a captured display does.
- **One display.** The display is the main display, at (0, 0), and the black cover of a captured display and full-screen pictures go there, whichever screen has the keyboard focus: `CGConfigureDisplayOrigin` succeeds and changes nothing; mirroring can only be turned off (`kCGNullDirectDisplay`), and any master is `kCGErrorIllegalArgument`; stereo is not supported (`kCGErrorRangeCheck` for stereo on, success for off, as the header describes); the fade effect is accepted, and no fade is drawn, as `CGDisplayFade` already does. Any other display ID is `kCGErrorIllegalArgument`.
- **`CGSetDisplayTransferByByteTable`** turns the byte tables into floats (/255) and calls the emulated `CGSetDisplayTransferByTable`, so `CGGetDisplayTransferByTable` reads them back; nothing reaches the host gamma.
- **The pointer in Cocoa windows.** While the mode is switched, `+[NSEvent mouseLocation]` and the first `NSScreen` have the emulated display's coordinates, and `+[NSScreen mainScreen]` answers with that screen wherever the keyboard focus is. A window that fills that display has them too (see `cocoa_display.m`); the frame of any other window keeps the host's. For such a window the guest's `convertScreenToBase:`, `convertBaseToScreen:`, `convertRectFromScreen:` and `convertRectToScreen:` convert between the two, so the pointer falls where it is in the window; a program that compares a converted point with that window's frame sees a difference.

### Full-screen pictures

A full-screen CGL or AGL context (`CGLSetFullScreen`, `aglSetFullScreen`) draws at the emulated mode's size, shown in a borderless window over the main screen, scaled to fit with black bars; the pointer is mapped through the same rectangle (`s32_display_host_frame`). With enlarging turned off in the app's settings, that rectangle has the mode's size, in the middle of the screen, for these contexts and for Cocoa and Carbon windows alike. Black windows on its four sides (`place_bars`) then hide what a game has outside its screen, often a title bar. They leave with the program, except on a screen with a camera: there they stay while another program is in front, below that program's windows, for as long as the game's window covers its display. A game may never take the event that tells it that it was left (Equilibrio), so while the program is active macOS is set to hide them by itself. The picture normally has the mode's own shape. Games of the CRT era often draw a fixed canvas, such as 800 × 600, stretched over whatever mode they asked for, as Chuzzle Deluxe does in 1280 × 1024: on the 4:3 monitors that offered those modes the canvas kept its shape, while square pixels squeeze it. So while the mode is switched away from the desktop's, the first frame whose fixed-function projection says something is examined: an axis-aligned orthographic projection over the full viewport, at least 160 × 120 units, whose shape differs from the mode's by more than 1%, makes the picture take the canvas's shape. A perspective projection (`glFrustum`, `gluPerspective`, or a projective matrix loaded or multiplied) on that context, then or later, keeps the mode's shape, since 3D programs size their projection to the mode. The choice holds until the mode changes or the context leaves full screen, and programs never see it: the display still reports the mode they set. The full screen window hides while another program is in front. A window that it covered may be empty and as large as the display (Peggle Deluxe, Plants vs. Zombies), so such windows turn transparent and let clicks through until the program is active again, or until it has left full screen and the window no longer covers the display. The black windows go with them.

On a screen with a camera the list of modes ends at the size below it. A size with the place beside the camera is accepted when a program asks for it, and it is in the list only for a program that has saved it: both of its numbers stand close together in the program's preferences or in a file it has read from `Library/Application Support`, `Library/Preferences` or `Documents` (`saved_settings.c`).

A context that is destroyed while another thread still has it current lives on until that thread lets go of it or ends. Apple's OpenGL frees it at once, and the next call of that thread crashes.

An `NSOpenGLContext` made from a CGL context keeps its view after `CGLReleaseContext`. `CGLDestroyContext` and `CGLClearDrawable` clear the drawable, and the object's `update` then attaches its view again.

A context leaves full screen when it is cleared (`CGLClearDrawable`, or `-[NSOpenGLContext clearDrawable]`, which SDL 1.2 calls before releasing its full-screen context), given another drawable, or destroyed; its window is then closed. `kCGLCPHasDrawable` reports a context drawing into an offscreen or full-screen framebuffer object as having a drawable.

### Tests

`tests/guest/cg_extra.c` draws into bitmap contexts and reads pixels back, writes a PDF through a guest consumer and reads it with the PDF calls, and runs the display, gamma and refresh calls headless. Expected output is the native arm64 run, except those last calls: natively they would change the real display or wait on it, so their lines follow this page. `generated_system`'s `CGDisplaySetDisplayMode(main, NULL, NULL)` line, which expected the old placeholder failure (1000), now expects `kCGErrorIllegalArgument` (1001).

## OpenGL, AGL and CoreVideo (`src/bridge/gl_more.c`, `src/bridge/agl.m`)

### Pbuffers

The arm64 host refuses pbuffers: natively, `CGLCreatePBuffer` returns `kCGLBadDrawable` and `CVOpenGLBufferCreate` fails. 32Silicon's contexts already render to framebuffer objects (`cgl.m`'s virtual drawables), so pbuffers are emulated on them.
- **Objects.** A pbuffer is a runtime record behind an opaque handle, shared by CGL and AGL (`AGLPbuffer` and `CGLPBufferObj` are the same handle). `CGLCreatePBuffer` and `aglCreatePBuffer` check what `CGLTypes.h` and `agl.h` require: a 2D, rectangle or cube-map target; `GL_RGB` or `GL_RGBA`; square cube maps; no mipmap levels for rectangles. Anything else is `kCGLBadValue` (`AGL_BAD_VALUE`). Retain, release and the retain count are the record's; `Destroy` is a release.
- **Rendering into one.** `CGLSetPBuffer` and `aglSetPBuffer` attach the context to an offscreen drawable the size of the requested level, so drawing goes to that context's framebuffer object. The context retains the pbuffer while attached, and `CGLGetPBuffer` and `aglGetPBuffer` report it with its face, level and screen. Attaching another pbuffer, or giving the context a window or another drawable, releases it. The record keeps what was drawn into each face and level: it is read back when the context leaves, or when another context is attached to the same pbuffer, and put back when one is attached again. A face or level no context drew into starts black, a depth pbuffer at 1.
- **Texturing from one.** `CGLTexImagePBuffer` and `aglTexImagePBuffer` read the pixels the attached context has drawn (with that context current and its framebuffer bound for reading) and load them into the texture bound to the pbuffer's target in the calling context, at every level and for every face of a cube map that has been drawn into. This is a copy at the time of the call: drawing into the pbuffer afterwards changes the texture only when the call is made again, a stricter form of the documented "bind" that callers following the documentation (call it again after drawing) cannot tell apart. A pbuffer no context drew into gives black. An unknown source buffer is `kCGLBadValue`.

### AGL additions

- **`aglCreatePixelFormat`** takes the same AGL attribute list as `aglChoosePixelFormat`, as real macOS does.
- **`aglDisplaysOfPixelFormat` and `aglDevicesOfPixelFormat`** report the one emulated display: an array holding `CGMainDisplayID()`, or the main `GDevice` from `GetMainDevice`, owned by the runtime for the rest of the run, and a count of 1.
- **`aglQueryRendererInfoForCGDirectDisplayIDs`** is `aglQueryRendererInfo` when the main display is in the list, and fails with `AGL_BAD_RENDINFO` otherwise.
- **`aglSetHIViewRef` and `aglGetHIViewRef`** attach the context to the view's window with the buffer rectangle set to the view's bounds in the window's content view (`HIViewGetBounds`, `HIViewConvertRect`), flipped to the bottom-left origin AGL uses; `aglUpdateContext` recomputes it. A view with no window is `AGL_BAD_DRAWABLE`. NULL detaches.

### GL 3 and extension entry points

`glBindBufferBase`, `glBindBufferRange` (with `GLintptr` and `GLsizeiptr` widened), the uniform-block and active-uniform queries, `glGetIntegeri_v`, `glGetUniformIndices` (whose array of guest string pointers is converted), `glUniformBlockBinding`, `glLockArraysEXT`, `glUnlockArraysEXT`, the four `glPNTriangles…` calls and `glSamplePass`/`glSamplePassARB` are not in the 13.3 headers, so `gen_gl_bridges.py` skips them. They are looked up in the host's OpenGL with `dlsym` and forwarded. On the host's 2.1 legacy context most of them only set a GL error, and the test records the host's errors.

### GLU callbacks

`gluTessCallback`, `gluQuadricCallback` and `gluNurbsCallback` register a libffi closure per guest function and callback kind, made once and kept for the run, as the generator's closures are. GLU passes no object to its callbacks, so the closure itself carries the guest function.
- **Data pointers** reach the guest as the guest addresses they were. The generated `gluTessVertex`, `gluTessBeginPolygon` and `gluNurbsCallbackData` pass guest memory as host pointers.
- **The combine callback** gets guest copies of the three coordinates, the four neighbour pointers and the four weights. The pointer it stores is handed back to GLU in host form, so later vertex callbacks see it as the guest stored it.
- **NURBS vertex, colour and texture coordinate** callbacks get four floats copied to guest memory, normals three. Only the documented callback kinds for each object are accepted; others are ignored, as GLU ignores unknown ones.

### CoreVideo

`CVDisplayLinkSetCurrentCGDisplayFromOpenGLContext`, `CVOpenGLTextureCacheCreate` and `CVOpenGLBufferAttach` take the host context and pixel format behind the guest's emulated CGL objects. Since the host creates no `CVOpenGLBuffer` (above), `CVOpenGLBufferAttach` can only ever be given NULL and returns `kCVReturnInvalidArgument`.

## CoreText (`src/bridge/ct_more.c`)

- **Arrays.** `CTFrameGetLineOrigins`, `CTRunGetAdvances`, `CTRunGetPositions` and `CTRunGetStringIndices` fill host arrays of the requested length (a zero length means "to the end", as the headers say) and convert them to guest floats and 32-bit `CFIndex`es.
- **Pointer calls.** `CTRunGetGlyphsPtr`, `CTRunGetAdvancesPtr`, `CTRunGetPositionsPtr` and `CTRunGetStringIndicesPtr` return NULL. `CTRun.h` says each "may return NULL even if there are glyphs", and callers then use the copying calls above. The host's arrays are host memory the guest cannot reach.
- **Paragraph styles.** `CTParagraphStyleCreate` converts each 12-byte i386 setting by its specifier: alignment, line break mode and writing direction are bytes; the indents, tab interval, line heights and spacings are CGFloats (4 bytes to 8); tab stops are a CF array; line-bounds options are an `unsigned long`. Unknown specifiers pass their bytes unchanged. `CTParagraphStyleGetValueForSpecifier`, which the generator forwards without converting, is registered by hand with the same table, so values read back.
- **Platform fonts.** An `ATSFontRef` is the runtime's own font ID (`fonts.c`'s, the same as an `FMFont`). `CTFontCreateWithPlatformFont` creates the host font for that ID and applies the size, matrix and attributes. `CTFontGetPlatformFont` returns the ID for a host font, and its descriptor when asked.
- **`CTFontManagerCompareFontFamilyNames`** forwards with the two family names converted. **`CTFontManagerCreateFontRequestRunLoopSource`** copies the guest block, and the host block calls it with the request dictionary and process ID, and returns its array.
- **`CVPixelBufferGetExtendedPixels`** narrows the four `size_t`s.
- **Font table tags.** `CTFontCopyAvailableTables` and `CGFontCopyTableTags` return arrays whose values are the tags themselves, not objects, so they come back as guest arrays with no value callbacks.
- **Undeclared 10.6 exports** that cairo and Moz2D look up with `dlsym`, built on public calls only: `CGFontGetGlyphsForUnichars` and its 10.4 name `CGFontGetGlyphsForUnicodes` (font, UTF-16 units, glyphs, count; true when every unit has a glyph) map through `CTFontGetGlyphsForCharacters` with a small per-font CTFont cache. `CGContextGetType` answers 4 for a bitmap context and 0 for any other, the two values the guests compare with besides 8 for IOSurface contexts, which the runtime cannot create. `CGContextSetCTM` makes `CGContextGetCTM` return the given transform, by concatenating the inverse of the current one first.

### Tests

`tests/guest/gl_ct_more.c` covers every function in these two sections on an offscreen CGL context. The expected output is the native arm64 run, except the pbuffer and AGL lines: the host has no pbuffers and the arm64 build has no AGL, so those lines are this page's emulated results, which follow `CGLTypes.h` and `agl.h`.

## Accelerate (`src/bridge/accelerate.c`, `src/bridge/lapack.c`)

- **vDSP, vForce and the C BLAS** are forwarded by `veclib_generated.h`, which `tools/gen_veclib.py` writes from the 10.6 headers. `veclib_newer.h` has what vDSP gained from 10.7 on. Strides and lengths widen, split complex numbers become a pair of host pointers, and set-ups are handles.
- **LAPACK and the Fortran names of the BLAS** take pointers to characters, 32-bit integers and floating point numbers only, which are the same on both sides. One bridge passes up to 30 of them for every name in `lapack_names.h`; the functions that return a number have another, and those that take a `SELECT` function a third, which calls the program's function. Names whose arguments changed after 10.6 (`dlarrv_`, `dlasq3_` and other internal ones) are left out, and so are the few that today's system no longer has (`second_`, `dsecnd_`, `dlazq3_`).
- **Missing:** `vBigNum`, and the 64 and 128-bit parts of `vBasicOps`.
- **`vfp.h`** passes SSE vectors in registers, so its functions are 32-bit code (`runtime/libs32/vector_math.c`) that calls vForce with four numbers.

`tests/guest/accelerate_newer.c` and `accelerate_vectors.c` cover the additions.

## The Unicode Converter, the Text Encoding Converter and Unicode utilities (`src/bridge/unicode_converter.c`)

The host still has all of these calls. They are forwarded with the objects behind opaque handles, as `carbon_misc.c` already does for `UnicodeToTextInfo`, and as the generated `TECObjectRef`, `TECSnifferObjectRef`, `TextBreakLocatorRef`, `UCTypeSelectRef` and `LocaleRef` bridges do, so objects from either side can be mixed.
- **Info objects.** `TextToUnicodeInfo` and `UnicodeToTextRunInfo` are handles to the host objects. The `Dispose` calls drop the handle and clear the guest's variable.
- **Counts and offsets.** `ByteCount`, `ItemCount` and `ByteOffset` are 4 bytes on i386 and 8 on the host. Offset arrays are converted both ways, and out-counts are narrowed. Byte buffers, `UniChar` strings, `TextEncoding`, `ScriptCode` and `UnicodeMapping` arrays have the same layout on both sides and are passed in place.
- **Runs.** The CarbonCore headers use 2-byte packing on both sides (measured with clang): an i386 `TextEncodingRun` is 8 bytes (12 on the host), a `ScriptCodeRun` 6 (10), a `LocaleAndVariant` 8 (12). Run arrays are converted element by element.
- **Run fallbacks.** `SetFallbackUnicodeToTextRun` registers a trampoline with a per-info record holding the guest function and `iInfoPtr`. The trampoline gives the guest copies of the source characters, a destination buffer of the offered size and the mapping, and copies the bytes the guest reports back.
- **`TECGetInfo`** copies the host's `TECInfo` (84 bytes, the same layout on both sides) into a new guest handle and disposes of the host one, so the guest can `DisposeHandle` it.
- **Type selection.** `UCTypeSelectFindItem` and `UCTypeSelectWalkList` pass the host a record as the `refcon`. The guest's list callback gets the guest's own list pointer and refcon, and guest cells for the string and options it returns.
- **`UCFindTextBreak`** and **`LocaleOperationGetLocales`** narrow their offsets and counts; locales come back as handles.

### Tests

`tests/guest/unicode_more.c`: expected output from the native arm64 run.

## The Thread Manager and Multiprocessing Services (`src/bridge/thread_manager.c`)

### Cooperative threads

The host's Thread Manager aborts the process when called, so the Thread Manager is emulated, following Threads.h and Inside Macintosh: Thread Manager.
- **Model.** Each thread `NewThread` makes is a host pthread with a guest stack of the requested size (`GetDefaultThreadStackSize` answers 512 KB, the default for a secondary thread on Mac OS X, and requests below 64 KB get 64 KB). The main thread is `kApplicationThreadID` (2); new threads get IDs from 0x10000. Only the thread holding the baton runs guest code; the others wait on one condition variable. The baton moves only when the running thread yields (`YieldToAnyThread`, `YieldToThread`), stops itself (`SetThreadState`), or ends, so threads never run concurrently, as cooperative threads promise.
- **Scheduling.** A yield asks the custom scheduler (`SetThreadScheduler`), then the debugger's scheduler, with a 16-byte `SchedulerInfoRec`; a ready thread they name runs next. Otherwise the suggested thread runs if it is ready, otherwise the next ready thread in creation order after the current one, wrapping round through the main thread. If nothing else is ready, the caller keeps running.
- **The main thread's event loop.** On Mac OS X, cooperative threads also ran while the application waited in its event loop. Once a thread exists, a 10 ms timer on the main run loop (common modes) yields from the main thread whenever another thread is ready, so threads run under `RunApplicationEventLoop`, `WaitNextEvent`, `CFRunLoopRun` and modal loops, whatever spins the main run loop.
- **Ending.** When a thread's entry returns, its result goes to the `threadResult` location given to `NewThread`, its terminator and the debugger's dispose proc run, and the baton passes on. `DisposeThread` on the current thread does the same with the given result and does not return. On another thread, it stores the result, runs the terminator and ends that thread when it next would run. The main thread cannot be disposed (`threadProtocolErr`).
- **States.** `GetThreadState` reports running for the baton holder, otherwise ready or stopped. A thread that stops itself yields; stopping the main thread when nothing else is ready is `threadProtocolErr`. Setting another thread to running yields to it. Unknown IDs are `threadNotFoundErr`.
- **Switchers and terminators.** A switch-in proc runs on the thread when it starts and whenever it gets the baton back, and a switch-out proc runs before it gives the baton away.
- **Pools.** `CreateThreadPool` adds to a count of premade cooperative threads, which `GetFreeThreadCount` and `GetSpecificFreeThreadCount` report and `kUsePremadeThread` uses up (`threadTooManyReqsErr` when none is left and `kCreateIfNeeded` is not set). Disposing with `recycleThread` returns one.
- **Preemptive threads** are `paramErr`: the Mac OS X Thread Manager does not provide them, and Multiprocessing Services is the replacement.
- **Critical sections** nest and are counted. With cooperative threads only, they do not change scheduling.
- **Task references.** `GetThreadCurrentTaskRef` returns a constant token for the process; `GetThreadStateGivenTaskRef` and `SetThreadReadyGivenTaskRef` take it (`threadBadAppContextErr` otherwise). The latter readies only stopped threads (`threadProtocolErr`).
- **Stack space.** `ThreadCurrentStackSpace` measures from the guest stack pointer at the call (for the current thread) or from the thread's last bridge entry down to its stack's base.
- **Other host threads** (MP tasks, pthreads, dispatch workers) are not Thread Manager threads: `GetCurrentThread` is `threadNotFoundErr` there, and `YieldToAnyThread` is a host yield.

### Multiprocessing Services

- **Notifications.** `MPCreateNotification` returns a handle to a record that holds at most one queue, one semaphore and one event group, as Multiprocessing.h describes. `MPModifyNotification` sets the target of its kind and its three parameters; `MPModifyNotificationParameters` changes the parameters of the target of a given `MPOpaqueIDClass`. `MPCauseNotification` notifies each target: a queue with `MPNotifyQueue` and the three parameters, a semaphore with `MPSignalSemaphore`, an event group with `MPSetEvent` and the first parameter as its flags.
- **Telling IDs apart.** MP IDs are opaque handles whose records carry no type, so `MPCreateSemaphore`, `MPCreateEvent` and `MPCreateQueue` (and their deletes) are wrapped: the wrapper calls whichever bridge was registered before it (`bridge_function` in `bridge.c` returns it) and records the kind of each new ID. A queue can be a target only where `MPCreateQueue` is bridged.
- **Timers.** A timer is a libdispatch timer source on a private serial queue. `MPArmTimer` takes an absolute uptime (nanoseconds, the runtime's `AbsoluteTime`), a delta (`kMPTimeIsDeltaMask`) or a `Duration` in the first word (`kMPTimeIsDurationMask`). When it fires, it notifies its target (a queue, semaphore, event group or notification), and it is deleted unless `kMPPreserveTimerIDMask` was set (native probe: a fired timer without the flag is an invalid ID). `MPCancelTimer` disarms it and stores the time left; it returns `noErr` even when the timer was not armed, as the host does.
- **Task storage.** An index is a pthread key, as on the host, so both families of functions work on it: Duke Nukem Forever makes one with `pthread_key_create` and uses it with `MPSetTaskStorageValue`. They are in `pthread.c`. Unknown or freed indexes are `kMPInsufficientResourcesErr`, the host's answer.
- **`MPExit`** posts the task's termination notification with the status and ends the calling MP task's thread. Called on the main thread it warns and returns: the application task cannot end this way.
- **`MPRemoteCall` and `MPRemoteCallCFM`** run the procedure on the main thread through the main dispatch queue and wait for its result, so the main thread must be in its run loop, as with the host's own call. On the main thread they call directly. There is no CFM on Intel, so the CFM form takes a plain function pointer.
- **`MPAllocate`** is a 16-byte-aligned guest allocation (up to 1 GB, `kMPMaxAllocSize`); **`MPBlockClear`** zeroes guest memory. **`_MPLibraryVersion`** and **`_MPLibraryIsCompatible`** forward, with the version string copied to the guest once.

### One thread model

The Apple events work registered main-thread-only versions of `GetThreadState`, `SetThreadState`, `YieldToThread`, `ThreadBeginCritical`, `ThreadEndCritical`, `SetThreadStateEndCritical`, `GetFreeThreadCount` and `GetSpecificFreeThreadCount` in `core_leftovers.c`, and `carbon_core.c` had a `sched_yield` `YieldToAnyThread`. The merge removed both, so every Thread Manager name is registered here, on the model above; with only the main thread it gives the answers the old versions gave (`core_leftovers`'s test passes unchanged). `MPExit` calls `s32_mp_task_exit` in `core_leftovers.c`, which posts the task's termination message (its two termination parameters and the exit status) to the task's notification queue, as returning from the task does.

### Tests

- `tests/guest/thread_manager.c` covers every Thread Manager call. Its expected output follows Inside Macintosh, since the host's Thread Manager aborts.
- `tests/guest/mp_more.c` covers the MP calls. Its expected output is the native arm64 run, except one line. Natively, `MPCancelTimer` reports no time left for a timer armed with a delta or a duration; it reports it correctly for an absolute time. The reference says the call returns the time remaining, so the emulation does that and the line follows the reference.

## CoreServices miscellany (`src/bridge/cs_misc.c`)

- **Pascal strings.** `PLstrcpy`, `PLstrncpy`, `PLstrcat`, `PLstrncat`, `PLstrchr`, `PLstrrchr`, `PLstrpbrk` and `PLstrstr` work on guest memory, so the pointers they return point into the guest's own strings. Concatenation stops at 255 characters; `PLstrstr` of an empty string returns the first character. The results match the host's functions run natively.
- **`DebugAssert` and `InstallDebugAssertOutputHandler`.** The handler is a host trampoline. The host formats the message, and the trampoline calls the guest's handler with guest copies of the strings and of the Pascal message. `DebugAssert` forwards.
- **CoreEndian flippers.** `CoreEndianInstallFlipper` installs a trampoline with a per-domain-and-type record holding the guest's proc and refcon; data the host passes is in guest memory (the generated `CoreEndianFlipData` passes it in place) or is copied in and out. `CoreEndianGetFlipper` returns the guest's own proc and refcon. For the host's built-in flippers (the resource types `ALRT`, `DITL`, `STR#` and the rest), it returns a guest-callable stub, one per host flipper, that runs the host's flipper on guest memory, so a guest can fetch one and call it or install it elsewhere. The emulated Resource Manager does its own flipping (`carbon_resources.c`) and does not consult these.
- **The sleep queue.** `SleepQInstall` and `SleepQRemove` keep the guest's records in a list. The runtime sends no sleep or wake messages, so the procs are never called.
- **Internet Config.** `ICGetSeed` forwards on the generated `ICInstance` handle. `ICEditPreferences` shows host UI, and `ICLaunchURL` opens a browser: in window sessions they forward, and headless they record the request and return `noErr` without doing it, as `LSOpenCFURLRef` does.
- **Launching.** `LSOpenCFURLRef`, `LSOpenFSRef`, `LSOpenFromURLSpec`, `LSOpenFromRefSpec`, `LSOpenApplication` and `LaunchApplication` share `ls_open.m`. The errors are those of 10.7: a missing item or application is `fnfErr`, an empty `FSRef` `nsvErr`, a file or scheme nothing opens `kLSApplicationNotFoundErr`, a file that is no application `kLSUnknownErr`, a bundle without a program `kLSNoExecutableErr`; the caller's outputs are then left alone. An application whose program has only an i386 slice is started as another 32Silicon process, with `/` as its folder, a `-psn_` argument unless the caller gives arguments, and the caller's environment added; documents and Apple events are not passed on to it. Everything else is opened by the host, or only logged headless. The applications that a program opened are in its list of processes after itself (`GetNextProcess`, `GetProcessInformation`, `GetProcessBundleLocation`, `GetProcessForPID`, `CopyProcessName`, `SetFrontProcess`) until they end; those of the user are not. An `'odoc'` event for such an application of the host goes to it through Launch Services, which hands documents over without the question whether this program may control the other one. `NSWorkspace`'s `launchApplication:`, `launchApplicationAtURL:options:configuration:error:`, `openFile:` and `openURL:` take the same path, and `NSTask` starts an i386 program through the runtime. `LSGetExtensionInfo` narrows its index.
- **The Keychain Manager.** Keychain items are CF objects, as the generated `KC…` calls make them, and searches are opaque handles. `KCGetAttribute` and `KCSetAttribute` convert the 12-byte i386 `KCAttribute` (tag, length, data pointer). `KCReleaseItem` and `KCReleaseSearch` release and clear the guest's variable. `KCAddCallback` installs a trampoline that builds a 36-byte guest `KCCallbackInfo`; `KCRemoveCallback` removes the guest proc and re-adds the others, since the host removes by proc. `KCFindAppleSharePassword` and `kcfindapplesharepassword` forward in window sessions; headless they return `errKCInteractionNotAllowed` without searching, since a search can bring up an unlock or access dialog. `KCSetInteractionAllowed` and `KCGetKeychainManagerVersion` forward.
- **Metadata queries.** `MDQueryGetResultAtIndex` and `MDQueryGetAttributeValueOfResultAtIndex` return handles (and 0 for an index out of range, where the host would crash); `MDQueryGetIndexOfResult` takes one. A query with a guest create-result function (`misc_more.c`'s `MDQuerySetCreateResultFunction`, reported by `s32_mdquery_guest_values`) holds the guest's own 32-bit values, which pass through unchanged; so do values from a guest create-value function, which are told apart from host objects because they fit in 32 bits. `MDQueryGetBatchingParameters` returns the six `size_t`s as a 24-byte structure through the hidden result pointer, and `MDQuerySetBatchingParameters` reads them from six stack words. `MDQuerySetSortComparator` keeps a per-query record and passes the guest two guest arrays of attribute-value handles, one entry per sorting attribute. `MDQuerySetDispatchQueue` takes the host queue.
- **SearchKit.** Document IDs and summary indexes are 4-byte `CFIndex`es on i386; arrays are converted both ways, and documents, URLs, names and indexes come back as handles (owned where the call's name says *Copy*). Scores are floats on both sides and are written in place.
- **Speech.** `SpeakText`, `SpeakBuffer`, `SpeakCFString` and `CopyPhonemesFromText` moved to the speech bridges ([`audio-midi-speech.md`](audio-midi-speech.md#speech-speechc)), whose `SpeechChannel` is a runtime record that sends speech through the audio tap; a NULL channel is still `paramErr`.
- **fp.h long double calls.** `x80told` and `ldtox80` convert between the 68K `extended80` and the x87 format. The host reads and writes an `extended80` as big-endian bytes, the 68K memory order (native probe: `ldtox80` of 2.0 stores the bytes `40 00 80 00 …`), so the bridge does too; the mantissa, with its explicit integer bit, is the same in both formats, so the conversion is exact. `relationl` compares the raw 80-bit values. `dec2numl` and `num2decl` convert through the host's `double` calls, as `fp.h` does wherever `long double` is `double`; `dec2numl` returns in `st(0)`.

### Tests

`tests/guest/cs_misc.c`: expected output from the native arm64 run, except the lines that would open a window, launch something, speak or search the keychain; those are not run natively and follow this page. No keychain item is created.

## The File Manager leftovers (`src/bridge/fs_extra.c`)

### Parameter blocks

Each `PB…Sync` call unpacks its i386 parameter block (offsets measured with clang for the 10.6 SDK, 2-byte packing: `FSRefParam` 72 bytes, `FSCatalogBulkParam` 64, `FSForkCBInfoParam` 38, `FSRangeLockParam` 46, `FSRefForkIOParam` 54) and calls the guest-visible `FS…` call it stands for through the bridge table, passing the guest's own pointers and the addresses of the block's output fields, so outputs land in the block. `ioResult` (offset 16) gets the result. The `Async` form does the same and then calls `ioCompletion` (offset 12) once with the block, before returning, on the calling thread, as the other parameter-block calls do; the operation is already complete when the routine runs. Natively the host's `Async` calls complete later (`ioResult` is 1 on return), so the test's two `Async` lines follow this rule rather than the host.

| Call | Stands for |
|---|---|
| `PBOpenIterator…`, `PBCloseIterator…` | `FSOpenIterator`, `FSCloseIterator` |
| `PBGetCatalogInfoBulk…`, `PBCatalogSearch…` | `FSGetCatalogInfoBulk`, `FSCatalogSearch` |
| `PBFSResolveNodeID…` | `FSResolveNodeID(ioVRefNum, ioDirID, newRef)` |
| `PBFlushVolume…` | `FSFlushVolume(ioVRefNum)` |
| `PBCreateFileAndOpenForkUnicode…` | `FSCreateFileAndOpenForkUnicode` |
| `PBGetForkCBInfo…` | `FSGetForkCBInfo` |
| `PBXLockRange…`, `PBXUnlockRange…` | `FSLockRange`, `FSUnlockRange` |

`FSCatalogSearch`, `FSResolveNodeID`, `FSFlushVolume`, `FSCreateFileAndOpenForkUnicode`, `FSGetForkCBInfo`, `FSLockRange` and `FSUnlockRange` are in `fs_more.c`; `tests/guest/fs_pb_more.c` exercises their parameter-block forms.

**`PBFSCopyFile`** has no documentation beyond its declaration, so it is a conversion bridge: the source and destination `FSRef`s become host `FSRef`s by path, the host's `PBFSCopyFileSync` runs, and `newRef` is converted back. Natively the host answers `paramErr` for every combination of fields tried (`notAFileErr` for a directory), and the test records that. `catInfo`, `spec` and `outName` are not converted (with a warning).

### Subscriptions, volume operations and file security

- **`FNSubscribeByPath`** subscribes on the host with a trampoline and a record holding the guest callback and refcon; the subscription is an opaque handle, as `FNSubscribe` makes it, so `FNUnsubscribe` takes either. `FNNotifyByPath` and `FNNotifyAll` forward.
- **Volume operations** (`FSCreateVolumeOperation`, `FSDisposeVolumeOperation`, `FSCancelVolumeOperation`) are host objects behind opaque handles, which the status calls expect.
- **`FSMountLocalVolumeAsync` and `FSMountServerVolumeAsync`** are documented failures, `errFSOperationNotSupported` with nothing mounted and no callback, as for the synchronous forms: mounting changes machine-wide state, and the server form would also reach the network.
- **`FSFileSecurity…`** forward on the host object behind the guest's handle (from the generated `FSFileSecurityCreate` or the CF mapping). `FSFileSecurityCreateWithFSPermissionInfo` converts the 16-byte i386 `FSPermissionInfo`, whose last field is the file security reference.

### FSEvents

`FSEventStreamCreate` and `FSEventStreamCreateRelativeToDevice` give the host a record as the context `info` (the guest's `retain` runs when the host first retains it and `release` at the end). The callback gets guest copies: the paths as an array of guest C strings, or as a CF array handle with `kFSEventStreamCreateFlagUseCFTypes`; the flags as 32-bit words; the event IDs as 64-bit values. The stream is an opaque handle, as the generated `FSEventStream…` calls expect. `FSEventStreamSetDispatchQueue` takes the host queue.

### Path calls and file operations

- **`FSPathCopyObjectSync`, `FSPathMoveObjectSync` and `FSPathMoveObjectToTrashSync`** forward; the target path the host allocates comes back as a guest `malloc` copy for the guest to `free`. A move updates the File Manager's node table (`s32_node_moved`), so FSRefs to the moved item follow it.
- **`FSPathMoveObjectToTrashAsync`** forwards with a status trampoline and context record; the trash is the host user's, as for the `FSRef` forms.
- **`FSPathFileOperationCopyStatus`** returns the current item as a guest `malloc` copy and the operation's `info` as the guest saw it: the guest address for operations started by the generated `FSPathCopyObjectAsync`, the guest context's `info` for those started here.
- **`FSFileOperationCancel`** and **`FSPathGetTemporaryDirectoryForReplaceObject`** forward.

### Tests

`tests/guest/fs_extra.c` works under `$TMPDIR`. Its expected output is the native arm64 run, except the two `Async` parameter-block lines (above) and the mount lines (natively they would mount). `FSPathMoveObjectToTrash…` and `FNNotifyAll` are not run: one fills the real Trash, the other notifies every process.

`tests/guest/fs_pb_more.c` covers the parameter blocks of the File Manager calls in `fs_more.c`. Each line of its expected output was checked against Files.h and `file-manager.md` (the search line is the `errFSBadIteratorFlags` that `FSCatalogSearch` gives for a block with no iterator).

## All documented failures

| Function | Result | Reason |
|---|---|---|
| `SCDynamicStoreSetValue`, `AddValue`, `RemoveValue`, `NotifyValue`, `SetMultiple` | false, `kSCStatusAccessError` | write the system's dynamic store; need root or a write entitlement |
| `SCNetworkInterfaceSetMTU`, `SetMediaOptions`, `ForceConfigurationRefresh`, `RefreshConfiguration` | false, `kSCStatusAccessError` | change a network interface for the whole machine |
| `SCPreferencesLock`, `Unlock`, `CommitChanges`, `ApplyChanges` (system preferences only) | false, `kSCStatusAccessError` | write or apply the machine's network configuration |
| `CSIdentityCommit` | false, `kCSIdentityPermissionErr` | changes the user and group database |
| `CSIdentityCommitAsynchronously` | false | the same |
| `FSMountLocalVolumeAsync`, `FSMountServerVolumeAsync` | `errFSOperationNotSupported`, no callback | mounting changes machine-wide state |

Not failures, but never done headless: user notifications, the network diagnostics window, `ICEditPreferences`, `ICLaunchURL`, opening documents, addresses and host applications, keychain searches for AppleShare passwords, posting events or tapping another process, and the screen refresh callbacks. Under `S32_NO_NETWORK`, everything that would leave the loopback interface is refused as described above.

## Conflicts between headers, documentation and the host

- **`CFMachPortGetContext`** is documented to return the context the port was made with; the host returns its `info` with NULL `retain` and `release`. The bridge returns the guest's whole context.
- **`CFBinaryHeapCompareContext`**: the host never calls its `retain` or `release`.
- **`MPCancelTimer`**: the reference says it returns the time remaining; the host reports none for timers armed with a delta or a duration, and the right time for an absolute deadline. The emulation follows the reference.
- **`extended80`** is declared as a native-endian `SInt16` and four `UInt16`s (MacTypes.h `Float80`); the host's `x80told` and `ldtox80` read and write it as big-endian bytes, the 68K memory order. The bridge follows the host.
- **`WSMethodResultIsFault`** reads a private `/kWSResultIsFault` key that WSMethodInvocation.h does not mention; the refused-network fault result includes it.
- **`PBFSCopyFile`** has no documented field mapping, and the host answers `paramErr` for every combination tried.
- **Asynchronous parameter blocks**: the host completes them later; 32Silicon completes them before returning, and the completion routine has run by then.
- **Pbuffers**: CGL and AGL declare them and the host exports them, but on arm64 the host refuses to create one (`kCGLBadDrawable`), and `CVOpenGLBufferCreate` fails. 32Silicon emulates pbuffers.
- **Private SystemConfiguration preferences**: the header allows a private preferences file, but the host refuses to lock or commit one in the scratch directory.
- **`CFPlugInInstanceGetFactoryName`** crashes natively for an instance made with `CFPlugInInstanceCreateWithInstanceDataSize`; the test does not call it.

## Decisions

- Headless user notifications take the default button (cancel with `kCFUserNotificationNoDefaultButtonFlag`), or the `S32_PANEL_ANSWERS` answer.
- Thread Manager: 512 KB default stacks, 64 KB minimum, IDs from 0x10000, preemptive threads `paramErr`, a 10 ms main-run-loop yield timer, and a host `sched_yield` when nothing else is ready.
- Records the host keeps as callback context (heap orderings, factory trampolines, CoreEndian flippers, GLU closures, MDQuery sorters, type-select lookups) live for the rest of the run.
- PDF name and string copies are kept per host pointer for the run.
- Display configuration never reaches the host; `kCGConfigurePermanently` lasts for the run.
- `MDQuery` values that fit in 32 bits are guest values from a guest create-value function.
- The `SpeechChannel` passed to these calls is an opaque handle to a host channel, the generator's convention; `NewSpeechChannel` belongs to the audio and speech work.

## Untested

- **Window sessions**: forwarded user notifications, the diagnostics window, `ICEditPreferences`, `ICLaunchURL`, host documents and applications through `ls_open.m`, AppleShare password searches, `CGEventPostToPSN`, `CGEventTapCreateForPSN`, forwarded screen refresh callbacks and `aglSetHIViewRef` with a real view (only NULL is run headless).
- **Things a test may not do**: anything beyond loopback (`SCNetworkConnectionStart` and `Stop`, Bonjour browsing, `WSMethodInvocationInvoke` to a server, the name registry against a running server), `FSPathMoveObjectToTrash…`, `FNNotifyAll`, creating keychain items (so `KCGetAttribute`, `KCSetAttribute` and the callbacks are run only on their error paths), speaking.
- **Not reached**: `CFPlugInInstanceCreate` for a factory declared in an i386 plug-in bundle; `FSEventStreamCreateRelativeToDevice`; `CVOpenGLBufferAttach` with a buffer (the host makes none); speech with a channel (nothing creates one yet); CFHost, CFNetService and SystemConfiguration callbacks actually firing; a Thread Manager thread calling a bridge that runs work on the main thread (it would deadlock, since the main thread waits for the baton without running its loop); `MPRemoteCallCFM`.
- **Backends**: the tests ran on the arm64 interpreter only, not on the x86_64 build's compat32 and interpreter backends.
