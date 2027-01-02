# Carbon UI model: specification

Most of Carbon's HIToolbox exists only in 32-bit macOS: windows, controls, menus, dialogs, the List Manager, TextEdit, MLTE, the data browser, Navigation Services and the rest. Where the 64-bit host still exports a HIToolbox function, it works on host objects, while 32Silicon's windows, ports and controls are emulated, so those functions are emulated too. This document is the model they share. It settles how HIToolbox objects are represented, which parts map to AppKit, how drawing, events, tracking, resources and nibs work, and how tests observe all of it headless.

Five specifications build on it:

- [`carbon-windows.md`](carbon-windows.md): MacWindows, MacApplication, HIToolbar, the Drag Manager, HIArchive, HIObject, IBCarbonRuntime, the rest of CarbonEvents and CarbonEventsCore, Events.h, AEInteraction, HIAccessibility, TypeSelect, the Translation Manager and HIWindowViews;
- the menus specification (Menus.h, MacHelp.h, HIMenuView.h);
- the controls specification (Controls.h, HIView.h, Appearance.h, HITheme.h and the HI*View headers);
- the dialogs and text specification (Dialogs.h, Lists.h, TextEdit.h, TSMTE.h, TextServices.h, TextInputSources.h, HITextUtils.h);
- the MLTE, data browser, Navigation Services and colour picker specification.

Those later specifications refer to sections of this one by name and add only what is particular to their family. This document follows the tier-2 process in [`docs/clean-room.md`](../clean-room.md). It and the tests it names were written from allowed sources only.

It builds on two specifications being implemented now: [`quickdraw.md`](quickdraw.md), which defines ports, regions, pixel maps and the window back buffer in guest memory, and [`carbon-core.md`](carbon-core.md), which defines the Memory Manager, the Resource Manager additions, the Scrap Manager and the UPP rule.

## Rules for the implementation

- Allowed:
  - this document, the family specifications and the tests in `tests/guest/` they name;
  - the headers of `MacOSX10.6.sdk` (Latin-1 text, read with `cat` or `iconv`) and of the current SDK, including their Rez templates (`*.r`);
  - the Apple documentation listed under [Sources](#sources);
  - the repository's current tree;
  - running 32-bit apps under 32Silicon and reading their call traces.
- Not allowed:
  - disassembling, decompiling or class-dumping any Apple binary;
  - Apple source code that was not published as open source;
  - other reimplementations of these APIs (Darling, GNUstep, Wine, Executor and similar).
- **No host side effects.** Headless runs never show a window, change the Dock, the menu bar, the cursor or the pasteboard, or read the host's real pointer, buttons or keyboard. Window sessions change only the process's own windows, menus, Dock tile and cursor, and, when the application selects or deselects one with `TISSelectInputSource` or `TISDeselectInputSource`, the current keyboard input source (the documented use: "an application can call TISCopyInputSourceForLanguage and then TISSelectInputSource"; [`carbon-dialogs.md`](carbon-dialogs.md#decisions), amendment 2, accepted). Headless runs still change nothing.
- Where a document is silent, follow the header comments and Apple's documentation. Where they are silent too, pick the simplest behaviour that keeps the documented invariants and record it under the document's Decisions.
- No app-specific code.

## What exists today

This is the state of `uiw-spec` at `b3c6b5c` (main plus the QuickDraw and Carbon Core specifications), read from the current tree. Later sections refer to it.

- **Files.**
  - `src/bridge/carbon_windows.m`: windows, window ports, nibs, menus built from nibs, cursors, the Scrap Manager, processes, Launch Services, standard alerts.
  - `src/bridge/carbon_events.m`: the Carbon Event Manager, timers, Apple event handler registration, keyboard layouts.
  - `src/bridge/carbon_ui.h`: `struct cwindow` and the functions the two share.
  - `src/bridge/carbon_resources.c`: the Resource Manager. It byte-swaps only `'CURS'` resources and the count of `'STR#'` resources when it loads them.
  - `src/bridge/input_script.m`: `S32_INPUT_SCRIPT` and the headless drag emulation.
- **Windows.** A `WindowRef` is an opaque handle (`handle_for_opaque`, in the `0xF0000000` range of `handles.c`) to a `struct cwindow`. Each window owns an `S32CarbonWindow` (`NSWindow`) whose content view is an `S32CarbonContainer` holding one `S32CarbonView`. The view draws the port's last flushed `CGImage`.
  - The content rectangle in global coordinates is kept in `guest[4]` and pushed to the `NSWindow` frame. A document window without a grow box is "scalable": it letterboxes the guest content into a larger host window.
  - Class and attributes are stored as given. Style masks follow the class.
  - Properties: up to 16 per window. Refcon: stored.
  - Groups: `struct cgroup` with a level; one group per class, made on demand.
  - Visibility and order are a linked list moved by `move_to_front`. Headless runs never order host windows. `SendBehind` does nothing headless. `FrontWindow` returns the first visible window in the list.
  - Activation and focus are one variable, `focus_window`. In window sessions they follow `NSWindow` key status. Headless, `headless_activate` posts activate and focus events.
  - Most window events (shown, hidden, activated, bounds changed, close) are posted to the queue, not sent.
- **Ports.** A window port is an opaque handle to `struct cport`, with a host `CGBitmapContext` the size of the content view, created on the first `QDBeginCGContext`. `GetPortPixMap` returns NULL for it. `quickdraw.md`, Phase 3, moves this buffer into guest memory.
- **Updates.** `InvalWindowRect`/`Rgn` set a `needs_update` flag; `ValidWindowRect`/`Rgn` and `BeginUpdate` clear it; `EndUpdate` does nothing. No update region exists. The receive loop turns the flag into a `kEventWindowUpdate` (value 1, `s32EventWindowUpdate`) when nothing else matches, and the built-in handler sends `kEventWindowDrawContent` (2) for any window.
- **Events.** One queue of `struct cevent` (class, kind, time, retain count, an optional `NSEvent`, up to 16 parameters). Targets (`struct ctarget`) have a handler list and one parent; every object's target has the application target as its parent. Handlers run newest first; `CallNextEventHandler` continues down the list, then the built-in handler, then the parent.
  - The dispatcher target routes mouse events to the window under the pointer, keyboard, text and command events to the focus target, and the rest to the application. An unhandled raw key-down becomes `kEventTextInputUnicodeForKeyEvent`.
  - The built-in application handler handles `kHICommandQuit`, `kHICommandClose`, hide/hide others/show all and `kEventAppQuit`. The built-in window handler handles the update event and `kEventWindowClose` (by disposing of the window) for every window, whether or not it asked for the standard handler.
  - `ReceiveNextEvent` pumps `NSApp` and translates native events (`translate_native`). `RunApplicationEventLoop`, `RunCurrentEventLoop` and `RunAppModalLoopForWindow` loop over it.
  - `ConvertEventRefToEventRecord` converts mouse-down/up and raw key events only, from the native event or the host pointer.
  - `Button`, `StillDown`, `GetCurrentButtonState` and `GetCurrentEventButtonState` read `[NSEvent pressedMouseButtons]`; `GetMouse` and `GetGlobalMouse` read `[NSEvent mouseLocation]`, which the input script replaces while a script is set; `GetKeys` reads the host's keyboard.
  - None of the classic Event Manager calls (`WaitNextEvent`, `GetNextEvent`, `EventAvail`, `PostEvent`, `FlushEvents`) exist.
- **Nibs.** `CreateNibReference(WithCFBundle)` parses `NAME.nib/objects.xib` (the IB Carbon XML archive) with `NSXMLDocument` and its `nameTable`. `CreateWindowFromNib` makes the window from `windowRect`, `carbonWindowClass`, `windowAttributes`, `windowPosition` and `title`, and turns the root control's subviews into AppKit views: `IBCarbonStaticText` → `NSTextField` label, `IBCarbonButton` → `NSButton` (command in its tag, `buttonType` 1 = default), `IBCarbonImageView` → `NSImageView`, `IBCarbonEditText` → `NSTextField`. Up to 256 nib controls are found by signature and ID (`GetControlByID`, `HIViewFindByID`). `SetMenuBarFromNib` builds an `NSMenu` whose items post `kEventCommandProcess` with the item's command, and adds Hide, Hide Others, Show All and Quit to the application menu.
- **Dumps and scripted input** (README):
  - `S32_WINDOW_DUMP=dir` writes `window-REF.png` half a second after a window built from a nib with a root control is shown, from AppKit's `cacheDisplayInRect:`.
  - `S32_INPUT_SCRIPT` moves a virtual pointer (swizzling `+[NSEvent mouseLocation]`) and posts `NSEvent`s, or, headless, calls the hit view's `mouseDown:`/`mouseUp:`/`mouseDragged:` and the first responder's `keyDown:`/`keyUp:` directly. `press`, `choose` and `views` work on AppKit views in the target window's content view.

## Model

### Objects and references

**HIObjects.** Windows, views (a `ControlRef` and an `HIViewRef` are the same reference), menus, toolbars, toolbar items, the application object and instances of app-registered classes are HIObjects. Since Mac OS X 10.2 they are CF types (HIObject Reference: "HIObjects are actually Core Foundation CF types … you can retain/release them").

- **Representation.** Each HIObject is a host object of an `NSObject` subclass, `S32HIObject`, and its guest reference is that object's CF handle (`s32_cf_to_guest`, the `handle_for` path of `handles.c`, which gives it a guest proxy with an `isa`). So the guest's `CFRetain`, `CFRelease`, `CFGetRetainCount`, `CFEqual`, `CFHash` and `CFShow` work on every `WindowRef`, `ControlRef`, `MenuRef` and `HIObjectRef`, and CF collections hold them like other CF objects (`HIToolbarCopyItems`, `HIWindowCopyDrawers`). This replaces the opaque handles used today (Correction 1).
  - `CFEqual(a, b)` sends `kEventHIObjectIsEqual` to `a`; the base class answers pointer equality.
  - `CFGetTypeID` returns one type ID for all HIObjects, distinct from every CF type ID, a decision (no getter for it is documented).
  - `CFCopyDescription` returns `<HIObject 0xREF [class ID]>`.
- **Retain counts.** An object starts with a count of 1. `CFRetain` and the per-family retain calls (`RetainWindow`, `RetainMenu`, …) add 1; `CFRelease` and the release calls (`ReleaseWindow`, `DisposeWindow`, `ReleaseMenu`, `DisposeControl` for controls removed from their window, …) subtract 1. At 0 the object is destroyed: the family's own teardown runs first (for a window: hide, `kEventWindowClosed`, dispose its views), then `kEventHIObjectDestruct` goes to each class's construct handler directly, most derived first, with that class's instance data as the refcon, then the event target and its handlers are freed. A destroyed reference is invalid: calls taking it return the family's invalid-reference error (`errInvalidWindowRef` -5600, `errUnknownControl` -30584, `menuInvalidErr` -5623) or do nothing.
- **Classes.** A class registry maps a class ID (a CFString) to: its base class, its construct proc (a guest `EventHandlerUPP`, or a built-in host constructor, or none for an abstract class), the event list and construct data given at registration, and counts of live instances and registered subclasses. The root class is HIObject itself, with the ID `com.apple.hiobject` (a decision; the 10.6 headers declare no constant for it). Built-in classes are registered at startup by the families: `com.apple.hiview` (`kHIViewClassID`) and the standard view classes (controls specification); the window, menu and toolbar classes; `com.apple.hitoolbaritem` (`kHIToolbarItemClassID`); `com.apple.HIApplication` (`kHIApplicationClassID`). The built-in classes' own IDs for windows, menus and toolbars are `com.apple.hiwindow`, `com.apple.HIMenu` and `com.apple.hitoolbar`, decisions.
- **`HIObjectRegisterSubclass(id, base, options, construct, n, events, data, &ref)`**. `base` NULL means HIObject. A taken ID is `hiObjectClassExistsErr` (-22080). An unknown base is `paramErr`. `options` must be 0 (`paramErr` otherwise). `construct` NULL makes an abstract class (10.4 and later). `ref` may be NULL.
- **`HIObjectCreate(id, initEvent, &obj)`**, following the HIObject Reference's numbered steps:
  1. Make the instance and its event target. Its retain count is 1.
  2. For each class from the root down to `id`: call the class's construct proc directly (not through dispatch; the call ref is NULL) with a `kEventClassHIObject`/`kEventHIObjectConstruct` event whose `kEventParamHIObjectInstance` is the new object as `typeHIObjectRef` and whose refcon is the class's construct data. The proc must set `kEventParamHIObjectInstance` to its instance data as `typeVoidPtr`. Then install the proc on the object's target for the class's event list, with the instance data as refcon. A proc that returns an error, or leaves no `typeVoidPtr` value, ends creation with that error (`paramErr` for the missing value): the classes already constructed get `kEventHIObjectDestruct`, and `*obj` is NULL.
  3. Send `kEventHIObjectInitialize` to the object's target: `initEvent` when given (it must be that class and kind, else `paramErr`), otherwise a new empty one. Handlers run most derived first; each is expected to call `CallNextEventHandler` first, which reaches the base classes' handlers and finally the root, which returns `noErr`. A result other than `noErr` destroys the object and is returned, with `*obj` NULL.
  4. Return `noErr` and the object.

  An abstract class is `hiObjectClassIsAbstractErr` (-22083) with `*obj` NULL.
- **Handler order on an object's target**, front to back: `kHIDelegateBefore` delegates (in the order added), the classes' handlers (most derived first), then handlers the app installs later go in front of all of these, as for any target (newest first). After the object's own handlers come the `kHIDelegateAfter` delegates, then the family's built-in handlers (standard and basic handlers, see below), then the parent target. A delegate's handlers run on the delegate's own target, and `HIObjectGetEventHandlerObject` inside them returns the object the delegate is attached to, not the delegate (HIObject.h).
- **Instance data.** `HIObjectDynamicCast(obj, id)` returns the instance data the class's construct proc stored, or NULL when `obj` is not of class `id` or a subclass. `HIObjectIsOfClass` is true for the object's class and all its bases.
- **`HIObjectUnregisterClass(ref)`**: `hiObjectClassHasSubclassesErr` (-22082) while a registered class has it as base, else `hiObjectClassHasInstancesErr` (-22081) while instances exist, else `noErr`. Subclasses are checked first, a decision.

**Other opaque references.** These are opaque handles (`handle_for_opaque`) to host records, as today: `EventRef`, `EventTargetRef`, `EventHandlerRef`, `EventHandlerCallRef`, `EventLoopTimerRef`, `EventLoopRef`, `EventQueueRef`, `WindowGroupRef`, `DragRef`, `MouseTrackingRef`, `IBNibRef`, `EventHotKeyRef`, `IconRef` (a runtime record of [`icons.md`](icons.md#iconrefs), not a CF object), and the window port (`CGrafPtr` of a window, [`quickdraw.md`](quickdraw.md#ports-the-current-port-and-the-current-device)). `HIArchiveRef` and `HIShapeRef` are CF objects (HIArchive is "a CFType and must be released via CFRelease"; HIShape is a host CF type).

**Structures guest code may read.** In the 10.6 headers every Toolbox object is opaque for i386 (`OPAQUE_TOOLBOX_STRUCTS` is 1): `WindowRecord`, `DialogRecord`, `ControlRecord`, `MenuInfo` and `GrafPort` cannot be reached. What guest code does read lives in guest memory with the documented layout:

- records the app owns and passes in: `EventRecord` (16 bytes: what 0, message 2, when 6, where 10, modifiers 14), `Rect`, `Point`, `RGBColor`, `HICommand`/`HICommandExtended` (14 bytes), `WindowDefSpec` (8), `GetWindowRegionRec`, `ControlID`, `EventTypeSpec`, `TypeSelectRecord` (70), `WStateData` (16);
- handles the Toolbox gives out whose contents are documented: resource handles (see [Resources](#resources)), `RgnHandle`, `PicHandle`, `PixPatHandle` and the other QuickDraw handles ([`quickdraw.md`](quickdraw.md#guest-visible-structures)), and the List Manager's `ListHandle` (a `ListRec`) and TextEdit's `TEHandle` (a `TERec`), which stay public in Carbon and whose layouts the dialogs and text specification gives.

Each of these is native-endian in memory unless a family says otherwise.

**Refcons and properties.** Windows, controls and menus each have one 32-bit refcon and a property list keyed by (creator, tag) with arbitrary bytes and an attribute word (`kWindowPropertyPersistent` etc.). Properties are copied on set and on get. Creator 0 is not special. There is no limit on the number of properties (today: 16, a limit to remove). The application has no refcon; `SetApplicationDockTileMenu` and similar are its only state.

### Event targets and handlers

- **One target per object.** Every HIObject has exactly one event target, made with the object, freed with it. `HIObjectGetEventTarget` and the family getters (`GetWindowEventTarget`, `GetControlEventTarget`, `GetMenuEventTarget`) return it. Besides those, there are the application target (the application object's target, `GetApplicationEventTarget`), the event dispatcher target, the event monitor target and the user focus target.
- **Containment** (Carbon Event Manager Programming Guide, "Event Targets and Containment Hierarchies" and its figure; GetUserFocusEventTarget): an event a target leaves unhandled goes to its parent.
  - A view's parent is its superview; a window's root view's parent is the window; a window's parent is the application.
  - A menu's parent is the user focus target, so an event a menu leaves unhandled continues at the focused view, its window and the application; a submenu's parent is the user focus target too, not its parent menu (the menus specification's amendment 1). A toolbar item's parent is the toolbar; a toolbar's parent is the application.
  - A custom HIObject that is not a view has no parent.
  - The application, dispatcher and monitor targets have no parent.

  Today every object's parent is the application (Correction 2).
- **The user focus target** is not a fixed target: an event sent to it goes to the focused view of the focus window, from there up the view hierarchy to the window and the application; with no focus window, to the application (GetUserFocusEventTarget).
- **Handler stacks.** Handlers on one target run newest first. `CallNextEventHandler` continues with the next handler on the same target, then the target's built-in handlers, then the parent's stack. A handler that called it has had everything after it run, so its result is final whatever it is, `eventNotHandledErr` included (Lion). A handler result other than `eventNotHandledErr` ends propagation and is the result of `SendEventToEventTarget`. A `kEventRawKeyDown` or `kEventRawKeyRepeat` that reaches the application target's built-in handler becomes `kEventTextInputUnicodeForKeyEvent` for the user focus target, so a key that a program sends to a control itself is typed there too (Lion). `kEventTargetDontPropagate` (`SendEventToEventTargetWithOptions`) stops at the target. `kEventTargetSendToAllHandlers` calls every handler and ignores results, along the whole propagation path, the user focus target's forwarding included; a `userCanceledErr` from any handler is the result, which the menus specification uses to cancel `kEventMenuBeginTracking` and `kEventMenuOpening` (its amendment 2).
- **Built-in handlers** sit at the bottom of a target's stack ("If a standard handler is installed, it is placed at the bottom of the stack").
  - Every window has the *basic* window handler: collapse, expand, zoom and toolbar requests, minimum/maximum size and ideal size answers, constraining, the dock tile menu, focus forwarding (CarbonEvents.h, "the basic window handler responds to this event by …").
  - A window with `kWindowStandardHandlerAttribute`, or after `InstallStandardEventHandler` on its target, also has the *standard* window handler: clicks, drags, resizing, closing, updates, activation, keyboard focus and the default and cancel buttons. Installation is counted; `RemoveStandardEventHandler` removes it when the count reaches 0, and clears the attribute.
  - The application target always has the basic application handler (`kHICommandQuit` → `kEventAppQuit` → quit; `kHICommandClose`; hide, hide others, show all; `kHICommandSelectWindow`; `kEventWindowGetClickModality`). The basic application handler also answers an unhandled `kHICommandPreferences` with a `kCoreEventClass`/`kAEShowPreferences` Apple event to the installed handlers (QA1079). `RunApplicationEventLoop` adds the standard application handler (a `kEventMouseDown` in the menu bar calls `MenuSelect` and then `HiliteMenu(0)`, `kHICommandAbout` shows `HIAboutBox`, `kEventAppleEvent` → `AEProcessAppleEvent`, quit Apple events end the loop; the menus specification's amendment 3) for its duration ("the standard handlers for menu events and Apple events are installed only when you call RunApplicationEventLoop").
  - Controls and menus have built-in handlers given by their family specifications.
  - The standard window handler is never installed on windows that did not ask for it (Correction 3).
- **Definition events never propagate; notifications do.** A `kEventClassControl` event that a view's definition answers (draw, hit test, part regions, data, tracking and the other requests of the controls specification's protocol table) stops at the view's target, whoever sent it: an unhandled one never reaches the superview, the window or the application. The control notifications (`kEventControlHit`, `Activate`, `Deactivate`, `ValueFieldChanged`, `AddedSubControl`, `RemovingSubControl`, `BoundsChanged`, `VisibilityChanged`, `TitleChanged`, `OwningWindowChanged`, `HiliteChanged`, `EnabledStateChanged`, `LayoutInfoChanged`, `OptimalBoundsChanged`) propagate as any event. The controls specification's Decisions proposed this (amendment 2), and it is accepted.
- **Sent and posted.** Notifications and requests that the documentation says are "sent" (show, hide, activate, bounds changes, collapse, focus, close, dispose, transitions, every control and menu event) are dispatched synchronously to the target with `SendEventToEventTarget` from inside the call that causes them. Only the events the documentation says are "posted" go to the queue: user input, `kEventWindowUpdate`, unhandled activate and deactivate events (for `WaitNextEvent`), timers' events, and events apps post. Today most window notifications are posted (Correction 4).

### Host mapping

| Object | Host | Drawn by |
|---|---|---|
| Window frame: title bar, close/minimise/zoom/toolbar buttons, resize edges, shadow | `NSWindow` (`S32CarbonWindow`) for titled classes | AppKit |
| Frames of frameless classes (plain, alternate plain, simple, overlay, help, sheet edges) | borderless `NSWindow` | 32Silicon, into the structure buffer |
| Window content: the port's pixels, every view in it | one `S32CarbonView` presenting the back buffer | 32Silicon (QuickDraw, HITheme, app code) |
| Menu bar and pop-up menus | `NSMenu` | AppKit (menus specification); custom menu content and custom items: `NSMenuItem` views showing 32Silicon's drawing |
| Toolbar | `NSToolbar` on the `NSWindow`, items mirroring the `HIToolbarItemRef`s | AppKit; custom-view items present their HIView's pixels |
| Standard panels (Navigation Services, colour picker, printing) | `NSOpenPanel`, `NSSavePanel`, `NSAlert`, `NSColorPanel`, `NSPrintPanel`, `NSPageLayout` | AppKit, never Carbon windows: `NavDialogGetWindow` is NULL and the colour picker has no `WindowRef` ([`carbon-text-browser.md`](carbon-text-browser.md); [`printing.md`](printing.md), whose Print and Page Setup dialogs `S32_PRINT_DIALOG` answers headless) |
| Dock tile | `NSDockTile` of the application | AppKit, from 32Silicon's image |
| Cursor | `NSCursor` | AppKit |

**Window levels.** Floating and utility windows have AppKit's floating level, others the normal one. While a floating panel is visible and the program is active, windows of the modal classes get the modal panel level, utility windows the utility level and help tags the help level, so that they are over the panels in the order of Carbon's window groups. Windows of other groups in front of a raised dialog get its level, as Carbon promotes such groups. Otherwise they all go back to their usual level, next to the program's other windows, because a raised window also covers other programs.

**Every HIView is drawn by 32Silicon**, standard and custom alike, into the window's back buffer: standard views with the host's `HITheme` calls (which the host still exports and which draw into any `CGContext`), QuickDraw-era controls in non-compositing windows with QuickDraw or HITheme on a context over the same pixels, custom views by their own `kEventControlDraw` handlers or `ControlDefUPP`s. No AppKit view stands in for a Carbon control. The reasons:

1. **One drawing surface.** QuickDraw apps draw into the same port the controls draw into, in a documented order (`DrawControls` after the app's own update drawing, `Draw1Control` on top, `EraseRect` under). With AppKit subviews, app drawing could never cover a control, the control could never cover app drawing, and `CopyBits` from the port would miss controls. [`quickdraw.md`](quickdraw.md) puts the back buffer in guest memory so apps can read and write window pixels; controls must be in those pixels.
2. **Carbon's control model.** Apps call `TrackControl` from their own event loops with action procs that run during tracking, subclass standard views (an HIView subclass of `com.apple.HIPushButton`), override parts with `kEventControlDraw`/`kEventControlHitTest`, embed controls in user panes, read `GetControlRegion`, and set values mid-track. AppKit controls own their tracking loops and drawing, so none of that could be honoured.
3. **Headless observability.** Tests read control pixels from the window port like any other pixels, without a window server.
4. **The look is still native.** HITheme on the host draws the current Aqua appearance.

The cost is that edit-text views need their own text input: they take keyboard events through the Carbon event path and input methods through the Text Services Manager, with `S32CarbonView` adopting `NSTextInputClient` and forwarding marked text as TSM events (dialogs and text specification).

**Transition.** Today's nib loader puts AppKit controls into nib windows, and iMovie HD and the games rely on it. Until the controls specification's first phase lands, that stays as it is. When it lands, the nib loader makes HIViews instead (see [Nibs](#nibs)), and `S32_INPUT_SCRIPT`'s `press`, `choose` and `views` work on HIViews (see [Headless observability and input](#headless-observability-and-input)) so harness scripts keep working.

**Windows.** One `NSWindow` per Carbon window, as today, kept for the window's whole life (headless too; headless windows are never ordered in).

- **Geometry is the guest's.** The Carbon Window Manager owns each window's content and structure rectangles in global coordinates; the host window follows them. In headless runs the host frame is set but never shown; nothing reads geometry back from the host except in window sessions, where user moves, resizes, minimising and full screen come back through the delegate (as today). The structure widths of titled classes are the host's (`frameRectForContentRect:`); for frameless classes they are fixed (see [`carbon-windows.md`](carbon-windows.md#geometry-and-regions)).
- **Order and activation are the guest's.** The Window Manager's z-order and active window are authoritative; the host's ordering is made to match after every change (`orderWindow:relativeTo:`), and only in window sessions. A host-initiated change (the user clicks another window) is reported to the guest as the corresponding Carbon events and applied to the guest's order.
- **Scalable windows** keep today's letterboxing.

**Coordinate systems.** Global coordinates are QuickDraw's: the main display's top-left at (0,0), v down, in guest display pixels (after `cgdisplay.m`'s emulated mode). On a MacBook with a camera in its picture that top is the camera's lower edge: `cgdisplay.m` leaves the strip beside the camera out of the display's size, and `s32_display_to_host` and `s32_display_to_guest` move points by it. The 72-DPI global space (`kHICoordSpace72DPIGlobal`) equals the global space; the screen-pixel space (`kHICoordSpaceScreenPixel`) equals it too, since every window is scale 1.0 (`HIWindowGetScaleMode` gives `kHIWindowScaleModeUnscaled`). Window space (`kHICoordSpaceWindow`) has its origin at the structure's top-left. A view's local space has its origin at the top-left of its bounds.

### Drawing

**The back buffer.** Each window has one back buffer: the guest-memory pixel map of its port ([`quickdraw.md`](quickdraw.md#phase-3-gworlds-pixel-maps-colour-tables-devices-the-color-and-palette-managers), "Window ports get guest-visible pixels"), `k32BGRAPixelFormat`, the size of the content region, bounds = portRect. Everything in the content region is drawn into it: QuickDraw drawing, CoreGraphics drawing through `QDBeginCGContext`, the window background, and every view. Frameless classes also have a structure buffer the size of the structure region, which `GetWindowStructurePort` returns and custom window definitions draw their frames into.

**Presentation.** Dirty parts of the back buffer are presented (copied into the `S32CarbonView`'s image and marked for display) after each event dispatch of an event loop (`RunApplicationEventLoop`, `ReceiveNextEvent`, `WaitNextEvent`, `RunAppModalLoopForWindow`, the tracking loops), at `QDFlushPortBuffer` and `HIWindowFlush`, and at `EndUpdate`. After `QDFlushPortBuffer`, `HIWindowFlush` and each movie frame drawn into the window, the view is also displayed at once, not at the next turn of the run loop: a program may stay in a loop of its own, on `StillDown`, `Delay` or `MoviesTask`. Flushes that follow each other faster than a display shows them wait for the next flush, or until the program sleeps, asks for the time, the mouse or the keys, or takes an event, since a program may flush after every shape. The copy of the pixels is made when the view draws. `DisableScreenUpdates` defers presentation until the matching `EnableScreenUpdates`, for a second at most. Headless runs present nothing; the pixels are in guest memory regardless. This is what `port_flush` does today, made region-based.

**Root and content views.** Every window, compositing or not, has a root view (`HIViewGetRoot`), whose local space is window space and whose frame is the structure, and a content view (`HIViewFindByID(root, kHIViewWindowContentID)`, ID `'wind'`, 1) covering the content region as its subview. A non-compositing window's content view takes no subviews from the app (`errNeedsCompositedWindow`, HIView.h) and holds the root control (controls specification). This is the controls specification's proposed amendment 1, accepted.

**Non-compositing windows** (no `kWindowCompositingAttribute`):

- **The update region** is a window-local region (QuickDraw's region format, owned by the window), empty at creation. `InvalWindowRect`/`InvalWindowRgn` add to it, clipped to the port rectangle ("The Window Manager clips it … to fit in the window's content region"); `ValidWindowRect`/`ValidWindowRgn` subtract. `GetWindowRegion(kWindowUpdateRgn)` returns it in global coordinates.
- **Exposure.** When content becomes visible that was not (show, uncollapse, grow), the newly exposed area is erased with the window's background (content colour, pattern, theme brush or the paint proc, see [`carbon-windows.md`](carbon-windows.md#phase-2-drawing-updates-and-the-classic-event-manager)) and added to the update region (IM, `PaintOne`: "erases the exposed area … and adds it to the window's update region"). `InvalWindowRect` does not erase.
- **The update event.** While a visible window without `kWindowNoUpdatesAttribute` has a non-empty update region and no update event outstanding, one `kEventWindowUpdate` is pending for it. It is generated when the queue is examined and nothing of higher priority matches (as `pending_update` does today), windows front to back. It is first sent to the window's target; if every handler returns `eventNotHandledErr`, it is posted for `WaitNextEvent`/`GetNextEvent` to return as `updateEvt` (Carbon Event Manager Reference, kEventWindowUpdate). Once delivered, no further update event comes for that window until it is invalidated again, even if `BeginUpdate` was not called (Window Manager Reference: "In Mac OS X, you only receive one update event").
- **`BeginUpdate(w)`** saves the port's visible region, sets it to visRgn ∩ (update region in local coordinates), and empties the update region. **`EndUpdate(w)`** restores the saved visible region and presents the window. They nest (checked on Lion): each `EndUpdate` restores the region that its `BeginUpdate` found, and a second `BeginUpdate` leaves nothing visible unless something has become invalid since. One `EndUpdate` too many does nothing. The saved region follows the window, so a `SetOrigin` in between does not shift it. Both do nothing on a compositing window.
- **The standard window handler** answers `kEventWindowUpdate` with `BeginUpdate`, `SetPort`, `kEventWindowDrawContent` to the window, `EndUpdate`. It answers `kEventWindowDrawContent` with `DrawControls`.
- **Showing.** `ShowWindow` on a non-compositing window sends `kEventWindowDrawContent` with the window's port current, before the window becomes visible ("right before a window is made visible"); if no handler handles it, the whole content is invalidated so an update event follows (Window Manager Reference, ShowWindow).
- **Controls** in a non-compositing window draw into the port with QuickDraw, or with HITheme into a context over the same pixels, when `DrawControls`, `Draw1Control`, `UpdateControls` or a control call that changes appearance runs. `kEventControlDraw` carries `kEventParamGrafPort` (the window port) and no `kEventParamCGContextRef` (CarbonEvents.h: the context is "only provided … when the owning window uses compositing mode").

**Compositing windows** (`kWindowCompositingAttribute`, fixed at creation):

- The root view and the content view (see "Root and content views" above) are the documented ones: frame widgets are subviews of the root (HIView Programming Guide, "The Root View") and apps embed into the content view. Root-view coordinates are window coordinates (structure top-left at 0,0).
- There is no update region, no `kEventWindowUpdate` and no `kEventWindowDrawContent` ("compositing windows do not receive these events"). Each view has a needs-display region (view-local). `HIViewSetNeedsDisplay`, `…InRect`, `…InRegion` and `…InShape` add to it, intersected with the view's visible area; showing a window or a view marks it all.
- **Rendering.** When an event loop is about to wait (or finds no event to return, also with a zero timeout, the idle point where the menus specification also runs idle menu enabling and updates the menu bar: its amendment 6), and at `HIViewRender`, `HIWindowFlush` and `QDFlushPortBuffer`, each window with needs-display views renders: views are drawn back to front (the content view first, a view before its subviews, siblings in z-order from back to front), each that intersects the dirty area receiving `kEventControlDraw` with:
  - `kEventParamCGContextRef`: a `CGBitmapContext` over the window's back buffer, translated and flipped so user space is the view's local space (origin at the top-left of its bounds, y down, 1 unit = 1 pixel) and clipped to the view's visible area ∩ the dirty area ("The context is already transformed and clipped appropriately for view-local drawing");
  - `kEventParamRgnHandle` (a QuickDraw region, view-local) and `kEventParamShape` (an `HIShapeRef`, view-local) for the dirty area within the view;
  - `kEventParamGrafPort`: the window port.

  A render of a window asked for while it renders, as by a draw handler that calls `QDFlushPortBuffer`, draws no view again and only presents what is drawn (iPoker's chip racks do this). The context is valid only during the handler, but some apps keep it and draw with it later (iPoker's chip count): between draws it is left in root view coordinates, as is seen from where that app aims its drawing. It is its own context over the back buffer, so what `QDBeginCGContext` returns is not changed by it. Before drawing, the dirty area of the content view is erased to the window's theme background. Then the needs-display regions are cleared and the window presented.
- QuickDraw drawing into a compositing window's port still writes the back buffer (it is the same pixels) but is overwritten by the next render of the views under it, as on Mac OS X.

**Pixels that tests may check.** Only what the documentation pins: QuickDraw drawing ([`quickdraw.md`](quickdraw.md)), fills with documented colours (the content colour of a `'wctb'`, `SetWindowContentColor`), and the region a draw is clipped to. HITheme output and frame appearance are not pinned.

### Events

**One queue, two views.** The main event queue (`GetMainEventQueue`) holds Carbon events, as today. The Carbon Event Manager and the classic Event Manager are two views of it.

- **Priorities.** `PostEventToQueue` honours its priority: high-priority events go before all standard ones, low after; FIFO within a priority. Posting an event that is already in a queue is `eventAlreadyPostedErr` (-9860) (Correction 5).
- **Activate events first.** Unhandled `kEventWindowActivated`/`kEventWindowDeactivated` are posted with high priority, so the classic view returns them before other queued events, as Inside Macintosh's priority list requires.
- **Update events last.** Pending `kEventWindowUpdate`s are generated only when no queued event matches the request (see [Drawing](#drawing)), front to back.
- **Coalescing.** While mouse coalescing is on (the default; `SetMouseCoalescingEnabled`), a mouse-moved or mouse-dragged event posted behind another of the same kind with nothing between them replaces it.

**The classic view** (Inside Macintosh: Macintosh Toolbox Essentials ch. 2; Carbon Event Manager Programming Guide, "Carbon Events Versus WaitNextEvent"):

- **Conversion** (`ConvertEventRefToEventRecord`, and the classic calls):

| Carbon event | `what` | `message` | `modifiers` |
|---|---|---|---|
| `kEventMouseDown`, `kEventMouseUp` | 1, 2 | 0 | key modifiers; `btnState` clear for a mouse-down, set for a mouse-up |
| `kEventMouseMoved`, `kEventMouseDragged` | 15 (`osEvt`) | `mouseMovedMessage` (0xFA) in bits 24-31 | key modifiers; `btnState` set when the button is up |
| `kEventRawKeyDown`, `kEventRawKeyRepeat`, `kEventRawKeyUp` | 3, 5, 4 | character code (`kEventParamKeyMacCharCodes`) in bits 0-7, key code in bits 8-15 | key modifiers | 
| `kEventWindowUpdate` | 6 | the window | input state |
| `kEventWindowActivated`, `kEventWindowDeactivated` | 8 | the window | input state, plus `activeFlag` for activation |
| `kEventWindowCursorChange` | 15 | `mouseMovedMessage` in bits 24-31 | input state |
| `kEventAppActivated`, `kEventAppDeactivated` | 15 | `suspendResumeMessage` (1) in bits 24-31, bit 0 set (`resumeFlag`) for activation, bit 1 (`convertClipboardFlag`) 0 | input state |
| `kEventAppleEvent` | 23 (`kHighLevelEvent`) | the event class | input state; `where` holds the event ID |
| `kEventControlTrack` | 1 | 0 | as a mouse-down |

  `when` is the event's time × 60 (ticks since startup, as `TickCount`). `where` is `kEventParamMouseLocation` in global coordinates when present, else the input state's pointer. `btnState` (128) is set when the mouse button is up ("btnState = 128; {set if mouse button up}"). An event that does not convert gives `false` and a null event. This corrects today's conversion (Correction 6).
- **`WaitNextEvent(mask, &e, sleep, mouseRgn)`** runs the event loop (timers fire, host events are pumped) until an event is available or `sleep` ticks pass. Each queued event, in priority order, is taken from the queue and dispatched to the event dispatcher target, so a handler that runs a loop of its own (`RunAppModalLoopForWindow` for a dialog a menu command opens) does not find the same event again:
  - if a handler handles it, the loop continues;
  - otherwise, if it converts and its `what` is in `mask`, it is returned (`true`);
  - otherwise, if it converts, it goes back to its place in the queue, except a mouse event that is no press or release;
  - otherwise it is discarded.

  When nothing is queued and a `mouseRgn` is given that does not contain the pointer, an `osEvt` mouse-moved event is returned without dispatch, each call while the pointer stays outside. When `sleep` passes with nothing to return, the result is a null event (`what` 0, `message` 0, `when` now, `where` the pointer, `modifiers` the input state) and `false`. A Carbon application "will block for the entire duration of the sleep parameter if there are no events".
- **`GetNextEvent(mask, &e)`** is `WaitNextEvent(mask, &e, 0, NULL)`.
- **`EventAvail(mask, &e)`** returns the event `WaitNextEvent` would return first, without dispatching or removing anything; activate and update events count; a null event gives `false`.
- **`PostEvent(what, message)`** accepts `mouseDown`, `mouseUp`, `keyDown`, `keyUp`, `autoKey` and `diskEvt` ("Do not attempt to post any other type"; others get `evtNotEnb` 1, a decision). It posts the Carbon equivalent with the input state's pointer and modifiers; `diskEvt` posts nothing and returns `noErr`, since no disk-inserted events exist.
- **The system event mask** (`SetEventMask`) does nothing: key-up events are returned without asking for them, as on Mac OS X.
- **`FlushEvents(whichMask, stopMask)`** removes queued mouse, key and disk events of `whichMask` from the front, up to but not including the first of `stopMask`; it touches no other events.

**The Carbon view**: `ReceiveNextEvent`, `RunCurrentEventLoop`, `RunApplicationEventLoop` and `RunAppModalLoopForWindow` keep their structure. `QuitApplicationEventLoop` and `QuitEventLoop` end the loop even when called from a timer or handler while the loop is waiting (Correction 7). `RunAppModalLoopForWindow` returns `windowWrongStateErr` (-5615) for an invisible window, and while it runs the dispatcher only delivers user input to the modal window and windows above it.

**Events posted to AppKit** (measured on macOS 27 with native programs): an event that is posted with `-[NSApplication postEvent:atStart:]` while `RunCurrentEventLoop` waits ends that loop at once with `eventLoopQuitErr` (-9876) and stays in the queue. This holds for every kind of event, for both ends of the queue and for posts of any thread, so `stopModal`, `stopModalWithCode:` and `abortModal` end it too, because they post an event. It happens once per loop, only to the innermost one, and not while something inside it waits for an event itself. An event that was posted before the loop began doesn't end it. `post_event` in `carbon_events.m` does the same. One difference is left: macOS hands no AppKit event out in `RunCurrentEventLoop`, while ours still takes those that were posted before or come in later.

**Dispatch** of input events by the event dispatcher target, extending `dispatch_destination`:

- A mouse event goes to the window under the pointer (`FindWindow`) or, when a tracking loop has captured the mouse, to that loop. Before a mouse-down, `kEventWindowGetClickModality` goes to the clicked window; a click blocked by a modal window is discarded. The window's standard handler (if any) turns the mouse-down into the `kEventWindowClick…Rgn` event for the part `FindWindow` reports (CarbonEvents.h); in a compositing window the click goes to the view under the pointer (`kEventControlClick`) instead.
- Keyboard and text events go to the user focus target. Command keys are matched against the menu bar first (menus specification).
- `kEventClassCommand` events go to the user focus target. Custom classes go to the application or to `kEventParamPostTarget`.
- Mouse-moved events also drive mouse tracking regions and view tracking areas (`kEventMouseEntered`/`Exited`) and `kEventWindowCursorChange`.

### Input state and tracking

**The input state** is one record per process: the pointer's global location, the mouse buttons, the modifier keys, the key map, the last click (time, location, count) and the time of the last user input event.

- It is updated whenever a user input event (mouse, raw key, modifiers changed) leaves the queue, by any path: dispatch, `ReceiveNextEvent` pulling it, the classic calls, the tracking loops, `FlushEvents` and `FlushEventQueue` excepted. So posted events move the pointer and press buttons as the user would. This is "the locally cached button state" `GetCurrentEventButtonState` reports.
- In a window session the host's own input reaches it the same way, through `translate_native`. Under `S32_INPUT_SCRIPT`, the script's virtual pointer feeds it. Headless runs never read the host: the pointer starts at the centre of the main display (as the input script's does), no button is down and no key is pressed.
- `Button`, `StillDown`, `WaitMouseUp`, `GetMouse`, `GetGlobalMouse`, `GetKeys`, `GetCurrentKeyModifiers`, `GetCurrentEventKeyModifiers`, `GetCurrentButtonState`, `GetCurrentEventButtonState`, `HIGetMousePosition`, `GetLastUserEventTime`, `EventRecord.modifiers` and `where` of events made from the state, and the synthesized parameters of `GetEventParameter` (today's `synthesized_param`) all read it. Today they read the host (Correction 8).
- `StillDown` is true while the button is down and no mouse-up is queued. `WaitMouseUp` is the same, but removes a queued mouse-up before returning false. (Inside Macintosh's text says `WaitMouseUp` returns TRUE when it finds and removes a mouse-up; the Carbon Event Manager Programming Guide's tracking example, `while (WaitMouseUp()) { … }`, and the classic usage need the meaning above, which is what this specification follows.)

**Tracking loops.** `DragWindow`, `GrowWindow`, `ResizeWindow`, `TrackGoAway`, `TrackBox`, `DragGrayRgn`, `DragTheRgn`, `TrackDrag`, `WaitMouseMoved`, `TrackMouseLocation`, `TrackMouseLocationWithOptions`, `TrackMouseRegion`, and in the other families `TrackControl`, `HandleControlClick`, `HIViewTrackMouseLocation`, `MenuSelect`, `PopUpMenuSelect`, `LClick` and `TEClick`, all share one loop:

1. Take the next mouse event (down, up, moved, dragged) from the queue, removing it and updating the input state; other events stay queued (timers still fire).
2. If none is queued: for the calls that assume a pressed button (all but the `TrackMouse…` calls and `HIViewTrackMouseLocation`), when the input state's button is up, finish as if released at the current pointer location. Otherwise wait for an event (pumping host events and the input script, firing timers) and go to 1.
3. Act on the event (move the outline or the window, hilite a part, report a result) and either finish (mouse-up, or the call's own condition) or go to 1.

So posted mouse events drive every tracking call deterministically, and tracking in a window session or under a script follows real or scripted input. On Mac OS X windows move and resize live, with no gray outline (Window Manager Reference, ResizeWindow; Carbon Porting Guide: "live dragging"). A mouse-up ends tracking and is consumed, except `TrackMouseLocationWithOptions` with `kTrackMouseLocationOptionDontConsumeMouseUp`.

### Resources

**Byte order.** Resource data is big-endian on disk. On Intel, "Mac OS X swaps bytes so that your application icon, menus, and other standard resources appear correctly" (Universal Binary Programming Guidelines), with "a set of pre-defined flippers … for most common resource manager … data types" (CarbonCore `Endian.h`), and private types stay as they are on disk. So the Resource Manager converts the types below to native order when it loads them into a handle (`GetResource`, `Get1Resource`, `GetIndResource`, `GetNamedResource`, `LoadResource`, …) and back to big-endian when it writes them (`WriteResource`, `UpdateResFile`, `CloseResFile`). The flipper for each swaps exactly the integer fields of the documented layout and leaves strings and bytes alone; data shorter than its fixed part, or whose counts run past its end, is left unconverted (and `ResError` is `noErr`), a decision. This extends `flip()` in `carbon_resources.c` (Correction 9).

| Type | Layout (offsets in bytes; Rez templates in the 10.6 SDK) | Integer fields |
|---|---|---|
| `'WIND'` | boundsRect 0, procID 8, visible 10 (byte), fill, goAway 12 (byte), fill, refCon 14, title 18 (Pascal), alignment byte to even, optional positioning word | rect, procID, refCon, positioning |
| `'wctb'`, `'dctb'`, `'actb'` | seed 0 (4), flags 4 (2), ctSize 6 (count − 1), then ctSize + 1 `ColorSpec`s (part 2, red 2, green 2, blue 2) | all |
| `'cctb'` | as `'wctb'` | all |
| `'CNTL'` | controlRect 0, value 8, visible 10 (byte), fill, max 12, min 14, procID 16, refCon 18, title 22 (Pascal) | rect, value, max, min, procID, refCon |
| `'MENU'` | menuID 0, width 2, height 4, procID 6, filler 8, enableFlags 10 (4), title 14 (Pascal), items (Pascal name, icon, key, mark, style bytes) to a 0 byte | menuID, width, height, procID, filler, enableFlags |
| `'MBAR'` | count 0, then count menu IDs | all |
| `'xmnu'` | version 0, count 2, entries (Menus.r) | every integer of each entry |
| `'DLOG'` | boundsRect 0, procID 8, visible 10, fill, goAway 12, fill, refCon 14, itemsID 18, title 20 (Pascal), alignment byte, optional positioning word | rect, procID, refCon, itemsID, positioning |
| `'ALRT'` | boundsRect 0, itemsID 8, stages 10, optional positioning word 12 | all |
| `'DITL'` | count − 1 at 0; per item: placeholder (4), rect (8), type (byte, bit 7 = disabled), length (byte), data, padding to even | count, each placeholder and rect; for `ctrlItem+resCtrl`, `iconItem`, `picItem` the 2-byte resource ID; for `helpItem` its 2-byte fields |
| `'dlgx'` | version 0, flags 2 (4) | all |
| `'alrx'` | version 0, flags 2 (4), refCon 6 (4), window type and fill (bytes), version 0: 16 filler bytes, title (Pascal) | version, flags, refCon |
| `'ictb'` | one 4-byte entry (data 2, offset 2) per item, then the tables they point to | the entries, and in each pointed-to table its integers (`'cctb'`-format tables and 20-byte text style tables: font, style, size, colours, mode) |
| `'STR#'` | count 0, then Pascal strings | count |
| `'CURS'` | data 0 (32), mask 32 (32), hotSpot 64 | all 34 words (as today) |
| `'ldes'` | version 0, rows 2, columns 4, cell height 6, cell width 8, vertical scroll (byte), fill, horizontal scroll (byte), fill, LDEF ID 14, has grow (byte), fill (ControlDefinitions.r) | version, rows, columns, cell height and width, LDEF ID |
| `'dftb'` | version 0, count 2, then per entry the 2-byte entry type and, for type 1, twelve 2-byte integers (flags, font ID, size, style, mode, justification, the six colour components) and the font name (Pascal), packed without alignment (Dialogs.r) | version, count, each entry type and the twelve integers of each type-1 entry |
| `'styl'` | `scrpNStyles` 0, then per element `scrpStartChar` (4), height, ascent, font (2 each), face and pad (bytes), size and three colour components (2 each) (TextEdit.h `StScrpRec`) | all but the face byte and its pad |
| `'tab#'` | version 0, count 2, then per tab an icon suite ID (2), the name (Pascal), 4 and 2 reserved bytes (HITabbedView.r) | version, count; for version 0 each icon suite ID |
| `'open'` | componentSignature 0 (4), reserved 4 (2), osTypeCount 6, then osTypeCount OSTypes (Navigation.h `NavTypeList`) | all |

`'STR '`, `'TEXT'` and other byte data need no change. QuickDraw's types (`'PICT'`, `'ppat'`, `'crsr'`, `'PAT '`, `'PAT#'`, `'clut'`, `'pltt'`, `'ICON'`, `'ICN#'`, `'cicn'`, `'SICN'`) keep the rules of [`quickdraw.md`](quickdraw.md#guest-visible-structures): their resource handles stay big-endian and the calls that read them convert. Font resources and `'icns'` stay big-endian ("Font-related resource types … are in big-endian format on both PowerPC and Intel"). Flippers an app installs with `CoreEndianInstallFlipper` for its own types run the same way, in both directions (carbon-core's Resource Manager owns that hook).

**Definition procedures.** `'WDEF'`, `'CDEF'`, `'MDEF'` and `'LDEF'` resources hold 68k or PowerPC code that cannot run. A procID, menu definition ID or list definition ID names such a resource only through a registration the app makes with i386 code:

- `RegisterWindowDefinition(resID, &spec)` and `RegisterControlDefinition(resID, &spec)` bind a resource ID to a `WindowDefUPP`/`ControlDefUPP` or to a `ToolboxObjectClassRef`;
- `CreateCustomWindow`, `CreateCustomControl`, `CreateCustomMenu` and `CreateCustomList` take a definition spec directly;
- HIObject subclasses of the window, view, menu and list classes, or `RegisterToolboxObjectClass` classes, implement a definition through events (`kEventWindowDrawFrame`, `kEventWindowHitTest`, `kEventWindowGetRegion`, `kEventControlDraw`, …).

The definition is then called through `cpu_call` with the documented messages. A resource ID with no registration and no built-in definition (the standard window IDs 0, 1, 64–70 and 124; the standard control, menu and list definitions) fails as the family says (for windows: `NewWindow` returns NULL, [`carbon-windows.md`](carbon-windows.md#phase-4-hiobject-archiving-custom-definitions-resources-and-nibs)). The code resource itself is never read.

**Resource-built objects** (`GetNewWindow`, `GetNewControl`, `GetMenu`, `GetNewMBar`, `GetNewDialog`, `Alert`, `LNew` with `'ldes'`) read the native-order handle the Resource Manager returns, and treat a missing optional field (the positioning word, `'dlgx'`, `'alrx'`, a same-ID colour table) as absent.

### Nibs

IB Carbon nibs are bundles whose `objects.xib` is an XML archive. `CreateNibReference`, `CreateNibReferenceWithCFBundle` and `DisposeNibReference` keep their behaviour (`-10`, "file not found", when there is no such nib, a decision recorded in the code).

- **Objects.** `CreateWindowFromNib`, `CreateMenuFromNib`, `CreateMenuBarFromNib` and `SetMenuBarFromNib` decode the named object into the same objects the API makes: a window as `CreateNewWindow` would make it (class, attributes including `kWindowCompositingAttribute`, content rectangle, title, position, standard handler), its root control's subviews as HIViews of the matching classes with their properties (control kind, title, value, minimum, maximum, ID, command, size, font, help text, layout bindings; the controls specification maps each `IBCarbon…` class), and menus as `MenuRef`s with their items (menus specification). Custom views (`IBCarbonHIView` with a class ID) are made with `HIObjectCreate` of that class, given the nib's frame and properties as `kEventHIObjectInitialize` parameters as the controls specification lists.
- **After decoding**, each window, view and menu made from the nib gets `kEventHIObjectCreatedFromArchive` (HIObject.h: "This event is also sent by IBCarbonRuntime after recreating a window, control, or menu from a nib file"), before the creating call returns.
- Until the controls specification's first phase lands, the current AppKit mapping of nib controls stays (see [Host mapping](#host-mapping)).

### Headless observability and input

Tests run headless (`S32_HEADLESS=1`), muted, deterministic and in a few seconds. Nothing reaches the screen.

**Observing UI state:**

1. **Through the API.** Bounds and regions (`GetWindowBounds`, `GetWindowRegion`, `HIWindowGetBounds`, `HIViewGetFrame`), classes and attributes, z-order (`GetWindowList`/`GetNextWindow`, `FrontWindow`, `GetWindowIndex`), activation (`IsWindowActive`, `IsWindowHilited`, `ActiveNonFloatingWindow`), focus, values of controls and menus, and the event sequences delivered to handlers the test installs. This is the main way.
2. **Through pixels.** A window port's pixel map is in guest memory: `GetPortPixMap(GetWindowPort(w))`, `GetPixBaseAddr`, `GetPixRowBytes`, `k32BGRAPixelFormat`. Tests check pixels only where the documentation pins them (see [Drawing](#drawing)).
3. **Through dumps.** `S32_WINDOW_DUMP=dir` writes `window-REF.png` for every window (not only nib dialogs, as today) half a second after it is shown, and again at each later `S32_INPUT_SCRIPT` action, from the back buffer, so it works headless. Frameless classes include their structure buffer; titled classes have no frame in the dump. `S32_COCOA_DUMP` keeps dumping AppKit windows.

**Driving input:**

1. **Posted events.** `PostEventToQueue` of a `kEventClassMouse` event (with `kEventParamMouseLocation` in global coordinates as `typeHIPoint` or `typeQDPoint`, `kEventParamMouseButton`, `kEventParamKeyModifiers`, `kEventParamClickCount`), a `kEventClassKeyboard` event (`kEventParamKeyMacCharCodes`, `kEventParamKeyCode`, `kEventParamKeyModifiers`) or the classic `PostEvent`. They go through dispatch, the classic view and the tracking loops exactly as host input does, and move the input state when they leave the queue.
2. **Direct sends.** `SendEventToEventTarget` to a window, view or menu target, for handler-level tests.
3. **`S32_INPUT_SCRIPT`** for harness runs. In headless runs its mouse and key actions on a Carbon window become Carbon events posted to the main queue at the scripted pointer (converted from the window's content coordinates to global ones), instead of `NSView` messages; today they reach `S32CarbonView`, which ignores them, so no Carbon handler sees a headless scripted click (Correction 10, reproduced by hand: a window with a mouse-down handler, run headless with `S32_INPUT_SCRIPT=0.5:click:50,50`, never calls the handler). Points in the visible menu bar are posted the same way, as Carbon mouse events at those global points, and `menu:` and `command:` resolve through the Menu Manager when the program has a Menu Manager menu bar (the menus specification's amendment 5). `press:x,y` hit-tests the window's HIView tree at the point and posts a mouse-down and, 50 ms later, a mouse-up at it; `choose:x,y=Item` finds the pop-up button view there, sets its value to the item with that title and sends its `kEventControlHit` and command; `views` logs each HIView's class ID, signature and ID, frame in `press` coordinates, title, value and visibility. AppKit windows keep today's behaviour.
4. **Panels.** Headless runs never show a panel. Every standard panel, Cocoa or Carbon (Navigation Services, the colour picker), is answered from `S32_PANEL_ANSWERS`, read with `getenv` at the moment the panel would be shown: its first `;`-separated answer is taken and the rest written back (`unsetenv` when none remain), so a guest test can `setenv` it just before the call. An answer is `cancel`, `ok` (the default button with the panel's current state), `save`, `dontsave`, `discard` or `review` (an ask dialog's button), `color:R,G,B` (0 to 65535, decimal or `0x`), or `/abs/path` or `~/path` items joined by `|`; an answer that does not fit the panel is `cancel` with a warning, and a panel with no answer left is cancelled. `S32_INPUT_SCRIPT`'s `panel:ANSWER` ends the frontmost running panel with that answer; headless, a panel that `S32_PANEL_ANSWERS` has no answer for waits for it while the script still has `panel:` actions pending. The grammar and its uses are [`carbon-text-browser.md`](carbon-text-browser.md#panels-and-headless-answers)'s.

## How the family specifications use this model

Each family specification:

- lists, per phase, every missing and host-exported function of its headers in one of four classes: behaviour, documented failure, trivial, or bridge to host (functions that touch only host-side objects, with the conversion they need);
- relies on this document for references and retain counts, targets and built-in handlers, drawing and presentation, the event and input model, tracking loops, resource formats and byte order, definition procedures, nibs and observability, and names the sections it uses;
- states its own Corrections with tests, and its Decisions.

The UPP rule of [`carbon-core.md`](carbon-core.md#model) holds for every UPP in these headers: `New…UPP(p)` returns `p`, `Dispose…UPP` does nothing, `Invoke…UPP(args…, upp)` calls the guest routine with `cpu_call`. Definition procedures, action procs, filters and callbacks declared `pascal` use the C convention on Mac OS X.

## Corrections

Existing behaviour that contradicts the documentation and that this model changes. The window family's Corrections ([`carbon-windows.md`](carbon-windows.md#corrections)) add more.

1. **WindowRefs are not CF objects.** `CFGetRetainCount` on a `WindowRef` stops the program with a host fault; MacWindows.h says to "use CFRetain instead of RetainWindow" since 10.2. Test: `carbon_hiobject`, the last five lines.
2. **Every target's parent is the application.** A view's parent must be its superview and the window (Carbon Event Manager Programming Guide). Tested by the controls specification; here, `carbon_windows_events` relies on window → application.
3. **The built-in window handler disposes of any window on `kEventWindowClose`**, though only the standard window handler does that ("The standard window handler responds to this event by calling DisposeWindow"). Test: `carbon_windows_events`, "close without the standard handler -9874, still valid 1".
4. **Window notifications are posted, not sent.** `kEventWindowShowing`, `Shown`, `Activated`, `BoundsChanging`/`Changed`, `Collapsing`/`Collapsed`, `FocusAcquired`/`Relinquish` must reach handlers during the call. Test: `carbon_windows_events`, the "show", "select W", "set bounds", "collapse and expand" lines.
5. **`PostEventToQueue` posts an event already in the queue** instead of returning `eventAlreadyPostedErr`. Test: `carbon_events_classic`, "post again -9860".
6. **`ConvertEventRefToEventRecord`** ignores the event's location and modifiers parameters, sets `btnState` when the button is down (it means up), and converts no window, application or mouse-moved events. Test: `carbon_events_classic`, the "convert" lines.
7. **`QuitApplicationEventLoop` from a timer** does not end `RunApplicationEventLoop` until another event arrives. Test: `carbon_windows_events`, last line (today a backup event is needed).
8. **Input state comes from the host.** `Button`, `StillDown` and `GetCurrentEventButtonState` read the real mouse, even headless, and ignore dequeued events ("returns the locally cached button state"). Test: `carbon_events_classic`, "pulled 1, button state 1 …" and "global mouse 40 30".
9. **Toolbox resources stay big-endian** in handles: only `'CURS'` and `'STR#'` counts are converted. Test: `app_carbon_ui_resources`, the first eight lines.
10. **Headless scripted input never reaches Carbon handlers** (see [Headless observability and input](#headless-observability-and-input)). No guest test: guest tests cannot set `S32_INPUT_SCRIPT`. Reproduce by hand as described there.

## Tests

The model is tested through the window family's tests (all in `tests/guest/`, each starting with `// sdk: 10.6`, expected output in `NAME.expected.pending`):

| Test | Model sections |
|---|---|
| `carbon_hiobject.c` | Objects and references (classes, creation order, destruction order, delegates, archiving, windows and the application as HIObjects, CF retain counts) |
| `carbon_windows_events.c` | Event targets and handlers (sent notifications, standard handler, built-in handler scope), Drawing (update region, `BeginUpdate`/`EndUpdate`, `kEventWindowDrawContent` before showing), the Carbon view's quit |
| `carbon_events_classic.c` | Events (classic view, conversion table, priorities, masks, posting), Input state |
| `carbon_windows_tracking.c` | Tracking loops driven by posted events, dispatch to the standard handler, mouse tracking regions |
| `app_carbon_ui_resources/` | Resources (byte order of every Toolbox type, private types unchanged), definition procedures |

Their sources, phases and today's results are in [`carbon-windows.md`](carbon-windows.md#tests). The later family specifications add tests for views, menus, dialogs and text.

## Sources

- SDK headers, `MacOSX10.6.sdk`, `Carbon.framework/Frameworks/HIToolbox.framework/Headers`: `MacWindows.h`, `CarbonEvents.h`, `CarbonEventsCore.h`, `Events.h`, `HIObject.h`, `HIArchive.h`, `HIView.h`, `Controls.h`, `Menus.h`, `Dialogs.h`, `HIToolbar.h`, `MacApplication.h`, `IBCarbonRuntime.h`, `Drag.h`, and the Rez templates `MacWindows.r`, `Controls.r`, `ControlDefinitions.r`, `Menus.r`, `Dialogs.r`; `CoreServices.framework/Frameworks/CarbonCore.framework/Headers/Endian.h`, `MacErrors.h`, `MacTypes.r`, `ConditionalMacros.h`; `QD.framework/Headers/Quickdraw.r`. Latin-1 text. Structure sizes and constant values were measured with clang for `-target i386-apple-macos10.6`.
- Apple, *Inside Macintosh: Macintosh Toolbox Essentials* (1993), https://developer.apple.com/library/archive/documentation/mac/pdf/MacintoshToolboxEssentials.pdf and the HTML pages https://developer.apple.com/library/archive/documentation/mac/Toolbox/Toolbox-NN.html: ch. 2 "Event Manager" (pp. 2-7 to 2-127), ch. 3 "Menu Manager" ('MENU', 'MBAR', pp. 3-151 to 3-155), ch. 4 "Window Manager" (pp. 4-67 to 4-129), ch. 5 "Control Manager" ('CNTL', 'cctb', pp. 5-118 to 5-123), ch. 6 "Dialog Manager" ('DLOG', 'ALRT', 'DITL', 'dctb', 'ictb', pp. 6-148 to 6-164).
- Apple, *Inside Macintosh: More Macintosh Toolbox*, https://developer.apple.com/library/archive/documentation/mac/pdf/MoreMacintoshToolbox.pdf (resource conventions).
- Apple, Carbon Event Manager Programming Guide: "Carbon Event Manager Concepts" https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/Carbon_Event_Manager/Concept/CarbonEventsConcept.html and "Carbon Event Manager Tasks" https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/Carbon_Event_Manager/Tasks/CarbonEventsTasks.html.
- Apple, Carbon Event Manager Reference (archived): https://web.archive.org/web/20090418184910/http://developer.apple.com/documentation/Carbon/Reference/Carbon_Event_Manager_Ref/Reference/reference.html and its deprecation appendix https://web.archive.org/web/20090426005645/http://developer.apple.com/documentation/Carbon/Reference/Carbon_Event_Manager_Ref/DeprecationAppendix/AppendixADeprecatedAPI.html.
- Apple, Event Manager Reference (archived): https://web.archive.org/web/20090608151816/http://developer.apple.com:80/documentation/Carbon/Reference/Event_Manager/Reference/reference.html.
- Apple, Window Manager Reference (archived): https://web.archive.org/web/20090703054811/http://developer.apple.com/documentation/Carbon/reference/Window_Manager/Reference/reference.html and https://web.archive.org/web/20090706023608/http://developer.apple.com/documentation/Carbon/reference/Window_Manager/DeprecationAppendix/AppendixADeprecatedAPI.html.
- Apple, HIView Programming Guide, concepts and tasks: https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/HIViewDoc/HIView_concept/HIView_concept.html and https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/HIViewDoc/HIView_tasks/HIView_tasks.html; HIView Reference (archived): https://web.archive.org/web/20090707223528/http://developer.apple.com/DOCUMENTATION/Carbon/Reference/HIViewReference/Reference/reference.html.
- Apple, HIObject Reference (archived): https://web.archive.org/web/20080724151258/http://developer.apple.com/documentation/Carbon/Reference/HIObjectReference/Reference/reference.html.
- Apple, Handling Carbon Windows and Controls, concepts and tasks: https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/HandlingWindowsControls/hitb-wind_cont_concept/hitb-wind_cont_concept.html and https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/HandlingWindowsControls/hitb-wind_cont_tasks/hitb-wind_cont_tasks.html.
- Apple, Upgrading to the Mac OS X HIToolbox (archived): https://web.archive.org/web/20090413/http://developer.apple.com:80/DOCUMENTATION/Carbon/Conceptual/Upgrading_HIToolbox/upgrading_hitoolbox_conc/upgrading_hitoolbox_conc.html.
- Apple, Carbon Porting Guide: https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/carbon_porting_guide/cpg_prepstruct/cpg_prep_struct.html (buffered windows, `QDFlushPortBuffer`, live dragging).
- Apple, QuickDraw Reference deprecation appendix (archived), `QDFlushPortBuffer`: https://web.archive.org/web/20090622020553/http://developer.apple.com/documentation/Carbon/Reference/QuickDraw_Ref/DeprecationAppendix/AppendixADeprecatedAPI.html.
- Apple, Universal Binary Programming Guidelines, "Swapping Bytes" (custom resource data, flippers): https://developer.apple.com/library/archive/documentation/MacOSX/Conceptual/universal_binary/universal_binary_byte_swap/universal_binary_swap.html and "Guidelines for Specific Scenarios" (font resources): https://developer.apple.com/library/archive/documentation/MacOSX/Conceptual/universal_binary/universal_binary_tips/universal_binary_tips.html.
- Apple, Technical Note TN2133, "Coalesced Updates": https://developer.apple.com/library/archive/technotes/tn2133/_index.html.
- This repository's tree at `b3c6b5c`: the files under [What exists today](#what-exists-today), `docs/specs/quickdraw.md` and `docs/specs/carbon-core.md`.
- Black-box: one headless run of a small test program under 32Silicon showing that scripted clicks never reach Carbon handlers (Correction 10).

Nothing Apple ships was disassembled, and no other implementation of these APIs was consulted.

## Decisions

- **`'dftb'` and `'styl'` join the flipper table** ([Resources](#resources)), as [`carbon-dialogs.md`](carbon-dialogs.md#decisions) proposed (amendment 1, accepted): the Dialog Manager reads dialog font tables in native order, and TextEdit's `TEStyleInsert` and `TEUseStyleScrap` read `'styl'` resource handles straight as `StScrpRec`s.
- **HIObjects are host `NSObject`s with CF handles** as guest references, so CF calls and collections work on them. One CF type ID serves all HIObjects.
- **Class IDs** without header constants: `com.apple.hiobject`, `com.apple.hiwindow`, `com.apple.HIMenu`, `com.apple.hitoolbar`.
- **Construction runs from the root class down**; destruction from the most derived up (documented). Unregistering checks subclasses before instances.
- **Every HIView is drawn by 32Silicon**, standard views with host HITheme; AppKit keeps the window frame, menus, toolbars, standard panels, the Dock tile and cursors (reasons under [Host mapping](#host-mapping)). Today's AppKit nib controls stay until the controls specification lands.
- **Geometry, order and activation are the guest's**; the host window follows.
- **`BeginUpdate` twice** needs `EndUpdate` twice; each restores what its `BeginUpdate` found.
- **Activate events are posted at high priority**, so the classic view returns them first.
- **`PostEvent` of other kinds** returns `evtNotEnb`; `diskEvt` posts nothing.
- **Input state**: one per process, updated when input events leave the queue; headless starts at the main display's centre with nothing pressed; `WaitMouseUp` is true while the button is still down.
- **Tracking loops** return at once when the button is up and nothing is queued, except the `TrackMouse…` calls.
- **Resource flippers** convert the Toolbox types in the table and leave short or inconsistent data unconverted; QuickDraw's types keep `quickdraw.md`'s rule.
- **Dumps** cover every window, from the back buffer.
- **Accepted amendments from the controls specification**: every window has a root view and a content view; control definition events never propagate, notifications do; `'tab#'` is in the flipper table.
- **Destroyed HIObjects keep their guest reference.** The host object stays allocated and marked destroyed, so a stale `WindowRef` is never reused for another object and every call on it sees an invalid reference instead of a different object.
- **Before-delegates run newest first.** HIObject.h: a delegate added with `kHIDelegateBefore` "will be added at the top of the delegate list … other delegates added later with the "Before" position will be positioned before this delegate"; after-delegates run in the order added. The object's own handlers (the app's, newest first, then the classes', most derived first) run between the two lists. This corrects "in the order added" for before-delegates above.
- **The standard window handler leaves `kEventWindowActivated` and `kEventWindowDeactivated` unhandled** after doing its own work, so they are posted for `WaitNextEvent` and reach handlers an app installs after the activation, unless a handler of the program has already seen them (the PopCap games call `ActivateWindow` before installing their window handlers and rely on the posted event).
- **A content click the standard handler cannot place** (no view takes it and `kEventWindowHandleContentClick` is unhandled) leaves the mouse-down unhandled, so it continues to the application target. Games that install their mouse handlers on the application target and give their windows the standard handler (Bejeweled 2, Zuma, Peggle, Bookworm, Plants vs. Zombies) depend on it.
- **`kEventWindowGetClickActivation`** is sent by the standard handler for a mouse-down outside the drag region of a window that is not active or not frontmost in its group, after the program had the mouse-down, and to any window while the application is inactive in a window session. A window without the standard handler is neither asked nor raised. It carries the location (`typeHIPoint`), the modifiers, the part code (also as `kEventParamWindowDefPart`), the window and the control under the pointer; the basic handler answers `kActivateAndIgnoreClick` for content, `kDoNotActivateAndHandleClick` for the close, zoom and collapse widgets, and `kActivateAndHandleClick` for the rest of the frame.
- **Unhandled update events are posted at low priority**, behind every other queued event.
- **Showing a non-compositing window** erases its content to the background, then sends `kEventWindowDrawContent`; the content joins the update region only when that event is unhandled. Uncollapsing and growing add the exposed area to the update region.
- **`kEventWindowDispose`** goes to every window's target (without propagating) when the window is destroyed, after `kEventWindowClosed`, as the definition protocol has it; Zuma's Revenge handles it.
- **The user focus target** is one fixed target whose built-in handler forwards to the focus window's target (and from there up), or to the application target when there is no focus window.
- **`kEventWindowCursorChange`** is sent, without propagating, to the window whose content is under the pointer for each mouse-moved event.
- **In window sessions, clicks on the host frame of a titled window** (title bar, buttons, resize edges) are left to AppKit, which reports moves, resizes, closing and minimising through the window delegate; they are not posted as Carbon mouse events.
- **Coming back to a collapsed window.** A full screen game may call `CollapseWindow` when it is left, and wait for `kEventWindowExpanded` before it goes on (Zuma Deluxe). AppKit doesn't always put that window into the Dock. When the program becomes active again in a window session, a collapsed window that isn't in the Dock is expanded, after `kEventAppActivated` is posted. One that is in the Dock stays there.
- **Hidden and shown.** `kEventAppHidden` and `kEventAppShown` are never in the queue. As on macOS, being hidden queues an event of kind 102 and being shown one of kind 103, and dispatching it sends `kEventAppHidden` or `kEventAppShown` to the application target's handlers. A program that looks at each event it takes from the queue and also has a handler is told once (WeddingDash switches its display mode each time it is told).
- **Headless pointer**: the input state's pointer starts at the centre of the guest display mode.
- **Accepted amendments from the MLTE, data browser, Navigation Services and colour picker specification** ([`carbon-text-browser.md`](carbon-text-browser.md#decisions)): `S32_PANEL_ANSWERS` is read at each panel, with the extended grammar and the `panel:` script action ([Headless observability and input](#headless-observability-and-input), item 4; this changes how Cocoa panels read their answers too); `'open'` joins the flipper table ([Resources](#resources)); standard panels are never Carbon windows ([Host mapping](#host-mapping)).
- **Resource flippers**: an `'ictb'` has no count of its own; its entries run up to the first table they point to, and a pointed-to table is read as a `'cctb'`-format table when its `ctSize` accounts exactly for its length, else as a 20-byte text style table. `'xmnu'` entries follow both versions of the Menus.r template (30-byte data entries, 2-byte skip entries).

## History

- Specification: the commit that adds this file, written from the sources above and the tree at `b3c6b5c`, with the window family's specification and tests.
- Amended with the three proposals of the controls specification's Decisions (root and content views for every window, the propagation rule, `'tab#'`), accepted.
- Amended with the three proposals of the MLTE, data browser, Navigation Services and colour picker specification (panel answers read at each panel with the `panel:` action, the `'open'` flipper, standard panels outside the Carbon window list), accepted and implemented with its Phase 1 (`src/bridge/panels.m`, `objc_foundation.m`, `input_script.m`, `carbon_resources.c`).
- Amended with the menus specification's seven proposals (menus' parent, send-to-all along the path, the built-in application handlers, the menu bar in `FindWindow`, scripted input in the menu bar, idle points, the host mapping row), accepted and implemented with its Phase 2.
- Implementation of the model: `src/bridge/carbon_hiobject.m` (HIObjects as CF objects, classes, retain counts, destruction), `carbon_events.m` (one target per object with parents, handler chains with delegates and built-in handlers, send options, the propagation rule, queue priorities and coalescing, the input state, sent notifications), `carbon_windows.m` (windows as HIObjects with root and content views, the standard and basic window handlers, update regions, exposure, compositing rendering, presentation, back-buffer dumps), `carbon_wm.c`, `carbon_resources.c` (the flippers) and `input_script.m` (headless scripted input as Carbon events), from this specification and the sources above.
- Amended with amendment 1 of [`icons.md`](icons.md#amendments-to-other-specifications): `IconRef` is an opaque reference to a runtime record, not a CF object; implemented with that specification's Phase 3.
