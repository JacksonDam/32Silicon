# Menus and help tags: specification

This specification covers the Menu Manager (`Menus.h`), the Carbon Help Manager (`MacHelp.h`) and the menu views of `HIMenuView.h`.

The tier-2 list (`tier2/carbon-menus.txt`) marks each function of these headers as missing (32-bit only, not provided), host (the host exports it, but nothing bridges it) or bridged (provided today). Its 128 missing and 84 host-exported functions are all classified here:

- **behaviour**: observable state, results, errors and events, specified in a phase;
- **documented failure**: an exact result for a call that the documentation says does nothing on Mac OS X, in the [table](#documented-failures);
- **trivial**: UPPs, accessors of stored fields and fixed answers, one line each in the [table](#trivial);
- **bridge to host**: none. Every function here works on emulated menus, windows or views, so none can be passed to the host.

The host-exported functions are reimplemented because the host's versions work on host `MenuRef`s, which the guest never has. The 7 bridged functions (`DrawMenuBar`, `HideMenuBar`, `HiliteMenu`, `InvalMenuBar`, `IsMenuBarVisible`, `MenuSelect`, `ShowMenuBar`) keep working; [Phase 2](#phase-2-the-menu-bar-on-the-host-selection-command-keys-and-commands) says how the new behaviour fits them.

Everything here rests on the shared model in [`carbon-ui.md`](carbon-ui.md): HIObjects and retain counts, event targets and built-in handlers, the host mapping, the event and input model, tracking loops, resources, nibs and headless observation. It also uses [`carbon-windows.md`](carbon-windows.md) (windows, `FindWindow`, the classic Event Manager, `ProcessHICommand`), [`carbon-core.md`](carbon-core.md) (handles, resources, UPPs), [`quickdraw.md`](quickdraw.md) (ports and regions) and [`text-drawing.md`](text-drawing.md) (font families). This document only adds what is particular to menus and help tags. It follows the tier-2 process in [`docs/clean-room.md`](../clean-room.md); it and the tests named below were written from allowed sources only.

## Rules for the implementation

The rules of [`carbon-ui.md`](carbon-ui.md#rules-for-the-implementation) apply unchanged. Each phase is implemented on its own, with its tests renamed from `.expected.pending` to `.expected` in the commit that lands it. A test that covers several phases is renamed with its last phase. The [proposed amendments](#proposed-amendments-to-the-shared-model) to `carbon-ui.md` and `carbon-windows.md` are part of Phase 2.

The phases build on the other specifications: Phase 1 on carbon-ui's HIObject representation and event targets (the window family's Phase 1) and carbon-core's resources; Phase 2 on the classic Event Manager, the input state and the tracking loop (the window family's Phases 2 and 3) and the nib loader (its Phase 4); Phase 3 on windows, `FindWindow` and event loop timers, and on the controls specification for views; Phase 4 on text-drawing's Phase 2 font family iterators; Phase 5 on HIObject subclassing (the window family's Phase 4) and the controls specification's views.

## What exists today

See [`carbon-ui.md`, "What exists today"](carbon-ui.md#what-exists-today). For menus, from the tree at `ae8f9e7`:

- **Nib menus.** `SetMenuBarFromNib` (`carbon_windows.m`) parses the IB Carbon archive and builds `NSMenu`s directly (`build_menu`): each item gets its `title`, `keyEquivalent` (lowercased), `keyEquivalentModifier` (an AppKit modifier mask) and `command` (in the item's tag), and the target `S32CommandTarget`; `separator` items become separator items and `submenu` children become submenus. `add_standard_application_items` appends Hide, Hide Others, Show All and Quit to the first menu. The result becomes `[NSApp mainMenu]`, headless too. No `MenuRef` exists for any of these menus.
- **Commands.** `-[S32CommandTarget fire:]` posts a `kEventCommandProcess` with `kHICommandFromMenu`, the tag as command ID, a NULL `MenuRef` and the `NSMenu` index plus 1 (`carbon_post_command`). `validateMenuItem:` always answers YES.
- **Key equivalents.** `pump_one` (`carbon_events.m`) offers every Command key-down to `[[NSApp mainMenu] performKeyEquivalent:]` first; a matched key never reaches the guest.
- **Bridged calls.** `MenuSelect` returns 0. `DrawMenuBar`, `InvalMenuBar` and `HiliteMenu` do nothing. `ShowMenuBar`/`HideMenuBar` call `[NSMenu setMenuBarVisible:]` in window sessions and do nothing headless; `IsMenuBarVisible` returns true headless and AppKit's state otherwise. `FindWindow` reports `inMenuBar` only in window sessions, from the host's menu bar height. `GetMenuEventTarget` returns the application target for any argument.
- **Scripted input.** `S32_INPUT_SCRIPT`'s `menu:File/Import` finds an `NSMenuItem` of `[NSApp mainMenu]` by title path and sends its action; `menu:?` lists the items. `command:XXXX` posts a `kEventCommandProcess` with `kHICommandFromMenu`, menu NULL and index 0.
- Every other function of these headers is unimplemented and fails soft.

## Model

### Menus

- **Representation.** A `MenuRef` is an HIObject of the built-in class `com.apple.HIMenu` ([`carbon-ui.md`, "Objects and references"](carbon-ui.md#objects-and-references)), so `CFRetain`, `CFRelease` and `CFGetRetainCount` work on it ("In Mac OS X v10.2 and later, all menus are Core Foundation CFTypes"). The class is abstract for `HIObjectCreate` (`hiObjectClassIsAbstractErr`); menus are made by the creation calls below, a decision.
- **Fields.** A menu has: a menu ID (`MenuID`, any value; "Zero is a valid menu ID in Carbon"); a title (a CFString, empty at creation) and a title icon (type and reference, none at creation); `MenuAttributes`, stored as given; an enable bit for the menu itself (enabled at creation); a width and height (0 at creation) and a size-invalid flag (set at creation); a QuickDraw font ID and size (0, 0) and a `CTFontRef` (NULL); a refcon and a property list (item 0 of the property and data calls); a definition (the standard one, an MDEF UPP, or an HIView class with its initialization event, see [Phase 5](#phase-5-custom-menu-definitions-and-menu-views)); help content and help callbacks ([Phase 3](#phase-3-the-help-manager)); the items; and an event target.
- **Retain counts.** A new menu has a count of 1. `RetainMenu` and `CFRetain` add 1; `ReleaseMenu`, `DisposeMenu` ("identical to ReleaseMenu") and `CFRelease` subtract 1. The hierarchical portion of the menu list, a menu bar handle and a parent item (`SetMenuItemHierarchicalMenu`, including the root menu's items, which are the regular portion) each hold one reference while they refer to the menu. `GetMenuRetainCount` returns the count.
- **Destruction.** At count 0: the definition gets `kMenuDisposeMsg` (MDEF) and the menu target gets `kEventMenuDispose` (sent to all handlers); the items are destroyed (releasing submenus held by reference, retained CFStrings, retained `IconRef`/`CGImageRef` icons, help strings and item views); a title icon is disposed of (`DisposeIconSuite` for a suite, released for an `IconRef` or `CGImageRef`: "When a menu with an title icon is disposed, the Menu Manager will dispose the icon also"); properties are removed ("When a menu is destroyed, all of its properties are removed automatically"); then the HIObject destruct sequence runs. A menu in the menu list or in a menu bar handle cannot reach 0.
- **Validity.** `IsValidMenu` is true for a live menu and false for NULL, a destroyed menu or any other reference. Calls that return `OSStatus` or `OSErr` return `menuInvalidErr` (-5623) for an invalid menu; other calls do nothing and return 0, false or NULL.
- **Event target.** `GetMenuEventTarget(m)` returns the menu's own target ([amendment 1](#proposed-amendments-to-the-shared-model) gives its parent).

### Items

Items are numbered from 1 ("The menu item index is one-based"). An index of 0 or past the last item is `menuItemNotFoundErr` (-5622) for calls with a result, and does nothing otherwise, except where a call gives index 0 a meaning (the menu itself, or "insert at the beginning").

Each item has these fields; the defaults are those of `AppendMenuItemTextWithCFString` with no attributes and command 0, which are also the defaults that `AppendMenu` gives an item without metacharacters ("an enabled item, without an icon or a mark, in the plain character style, and without a keyboard equivalent").

| Field | Default | Calls |
|---|---|---|
| Text: a CFString, and whether it was last set from a Pascal string | empty, CFString | `SetMenuItemTextWithCFString`, `CopyMenuItemTextAsCFString`, `SetMenuItemText`, `GetMenuItemText`, `kMenuItemDataText`/`CFString` |
| Attributed text | none | `HIMenuSetAttributedItemText`, `HIMenuCopyAttributedItemText` |
| Text encoding | the application text encoding (`kTextEncodingMacRoman`, 0) | `SetMenuItemTextEncoding`, `GetMenuItemTextEncoding` |
| Attributes (`MenuItemAttributes`) | 0; the disabled state is `kMenuItemAttrDisabled`, the icon's is `kMenuItemAttrIconDisabled` | `ChangeMenuItemAttributes`, `GetMenuItemAttributes`, enabling calls |
| Command key: a character code in the application text encoding | 0 (none) | `SetMenuItemCommandKey(…, false, k)`, `SetItemCmd` |
| Virtual key code | 0 | `SetMenuItemCommandKey(…, true, k)` (also sets `kMenuItemAttrUseVirtualKey`) |
| Key glyph | 0 | `SetMenuItemKeyGlyph`, `GetMenuItemKeyGlyph` |
| Modifiers (`kMenuShiftModifier` 1, `kMenuOptionModifier` 2, `kMenuControlModifier` 4, `kMenuNoCommandModifier` 8) | 0: the Command key alone ("By default, the Command key is always specified") | `SetMenuItemModifiers`, `GetMenuItemModifiers` |
| Special keyboard-equivalent value: 0x1C (text encoding in the icon field), 0x1D (reduced `'ICON'`), 0x1E (`'SICN'`) | 0 | `SetItemCmd`, `GetItemCmd` |
| Mark: one byte in the application text encoding, returned zero-extended | 0 (`noMark`) | `SetItemMark`, `GetItemMark`, `CheckMenuItem` (`checkMark` 0x12), `SetMenuCommandMark` |
| Style (`Style`) | 0 (plain) | `SetItemStyle`, `GetItemStyle` |
| Resource icon number (resource ID − 256) | 0 | `SetItemIcon`, `GetItemIcon` |
| Handle icon: a type (`kMenuNoIcon` 0 … `kMenuIconResourceType` 9) and a handle or reference | `kMenuNoIcon`, NULL | `SetMenuItemIconHandle`, `GetMenuItemIconHandle` |
| Command ID | 0 | `SetMenuItemCommandID`, `GetMenuItemCommandID` |
| Submenu: a `MenuRef` held by reference, or a menu ID | none | `SetMenuItemHierarchicalMenu`, `SetMenuItemHierarchicalID`, `SetItemCmd(0x1B)` with the mark |
| QuickDraw font ID; `CTFontRef` | 0; NULL | `SetMenuItemFontID`, `HIMenuSetFont` |
| Indent level | 0 | `SetMenuItemIndent`, `GetMenuItemIndent` |
| Refcon | 0 | `SetMenuItemRefCon`, `GetMenuItemRefCon` |
| Properties | none | `SetMenuItemProperty` and the rest |
| Invalid flag | clear | `InvalidateMenuItems`, `IsMenuItemInvalid`, `UpdateInvalidMenuItems` |
| Help content, item view class | none | [Phase 3](#phase-3-the-help-manager), [Phase 5](#phase-5-custom-menu-definitions-and-menu-views) |

- **Separators.** An item is a separator when it has `kMenuItemAttrSeparator`, or when its text begins with a hyphen and it does not have `kMenuItemAttrIgnoreMeta` (IM: "You can specify the first character that defines the text of a menu item as a hyphen to create a divider line"; Menus.h: with IgnoreMeta "metacharacters in the text of this item (such as the dash) are ignored"). Parsing never sets `kMenuItemAttrSeparator`; separators are recognised when needed. A separator is never selectable and gets no `kEventCommandUpdateStatus`.
- **Section headers** (`kMenuItemAttrSectionHeader`) are "disabled and unselectable"; **hidden items** (`kMenuItemAttrHidden`) take no space, cannot be chosen, and take part in command-key matching only with `kMenuItemAttrDynamic` or `kMenuItemAttrIncludeInCmdKeyMatching`.
- **Dynamic groups.** Consecutive items with `kMenuItemAttrDynamic` and the same command key character (or none), where no item after the first has `kMenuItemAttrNotPreviousAlternate`, form a group. While a menu is displayed or tracked, one member is shown: the first whose modifiers equal the current modifier state (the input state's Shift, Option, Control and Command keys, Command counted unless the member has `kMenuNoCommandModifier`), or the first member when none matches, a decision. The others take no space. `MenuSelect` returns "the item number of the item that was visible when the menu closed".

### Text and encodings

- Pascal strings are converted with the item's text encoding (the menu title with the application text encoding); characters that do not convert back become `?` (as window titles do), and results longer than 255 bytes are cut at 255.
- `SetMenuItemTextWithCFString`, `SetMenuTitleWithCFString`, `AppendMenuItemTextWithCFString` and `InsertMenuItemTextWithCFString` keep `CFStringCreateCopy` of the string (a copy of a mutable string, the same object retained for an immutable one); later changes to a mutable string have no effect. `CopyMenuItemTextAsCFString` and `CopyMenuTitleAsCFString` return a string the caller releases.
- `SetMenuItemText`, `AppendMenuItemText` and `InsertMenuItemText` take the text as it is, without metacharacters. The item remembers that its text came from a Pascal string, for `CopyMenuItemData` ("return only that text format").
- **Encodings and the 0x1C value.** `SetItemCmd(m, i, 0x1C)` makes the item's icon number its text encoding (IM: "specify a value of $1C to indicate that the item has a script code"); then `GetItemIcon` returns the encoding and `SetItemIcon` sets it. `SetMenuItemTextEncoding(m, i, e)` sets the encoding; on an item whose special value is 0x1C it also clears the special value and the icon number ("the values in the menu item's command key and icon ID fields are cleared and replaced"). `GetMenuItemTextEncoding` returns the encoding (the icon number while the special value is 0x1C).

### Keyboard equivalents

- **The classic field.** `GetItemCmd` returns 0x1B (`hMenuCmd`) when the item has a submenu, else the special value when one is set, else the command key's low byte. `SetItemCmd(m, i, c)`:
  - 0x1B: the item gets a submenu by ID, the ID being the current mark; the mark becomes 0 ("you should provide the menu ID of the submenu as the item's marking character");
  - 0x1C, 0x1D, 0x1E: the special value becomes `c`, the command key 0, and any submenu is removed;
  - anything else: the command key becomes `c`, the special value 0, and any submenu is removed (0 removes the key).
- **The Carbon calls.** `SetMenuItemCommandKey(m, i, false, k)` sets the command key to `k` and clears the special value; it never makes a submenu (Mac OS X 10.3 and later read 0x1A–0x21 "as the ASCII character for that value"). When `k` is one of the metavalues listed in Menus.h, the key glyph is set too, from this table (a decision for "an appropriate value"):

  | `k` | Glyph |
  |---|---|
  | `kEnterCharCode` 3 | `kMenuEnterGlyph` 0x04 |
  | `kHomeCharCode` 1, `NSHomeFunctionKey` 0xF729 | `kMenuNorthwestArrowGlyph` 0x66 |
  | `kEndCharCode` 4, `NSEndFunctionKey` 0xF72B | `kMenuSoutheastArrowGlyph` 0x69 |
  | `kHelpCharCode` 5, `NSHelpFunctionKey` 0xF746 | `kMenuHelpGlyph` 0x67 |
  | `kBackspaceCharCode` 8 | `kMenuDeleteLeftGlyph` 0x17 |
  | `kTabCharCode` 9 | `kMenuTabRightGlyph` 0x02 |
  | `NSBackTabCharacter` 0x19 | `kMenuTabLeftGlyph` 0x03 |
  | `kLineFeedCharCode` 10 | `kMenuNonmarkingReturnGlyph` 0x0D |
  | `kPageUpCharCode` 11, `NSPageUpFunctionKey` 0xF72C | `kMenuPageUpGlyph` 0x62 |
  | `kPageDownCharCode` 12, `NSPageDownFunctionKey` 0xF72D | `kMenuPageDownGlyph` 0x6B |
  | `kReturnCharCode` 13 | `kMenuReturnGlyph` 0x0B |
  | `kEscapeCharCode` 0x1B | `kMenuEscapeGlyph` 0x1B |
  | `NSClearDisplayFunctionKey` 0xF73A | `kMenuClearGlyph` 0x1C |
  | `kLeftArrowCharCode` 0x1C, `NSLeftArrowFunctionKey` 0xF702, 0x2190 | `kMenuLeftArrowGlyph` 0x64 |
  | `kRightArrowCharCode` 0x1D, `NSRightArrowFunctionKey` 0xF703, 0x2192 | `kMenuRightArrowGlyph` 0x65 |
  | `kUpArrowCharCode` 0x1E, `NSUpArrowFunctionKey` 0xF700, 0x2191 | `kMenuUpArrowGlyph` 0x68 |
  | `kDownArrowCharCode` 0x1F, `NSDownArrowFunctionKey` 0xF701, 0x2193 | `kMenuDownArrowGlyph` 0x6A |
  | `kSpaceCharCode` 0x20 | `kMenuSpaceGlyph` 0x09 |
  | `kDeleteCharCode` 0x7F, `NSDeleteFunctionKey` 0xF728 | `kMenuDeleteRightGlyph` 0x0A |
  | `NSF1FunctionKey` 0xF704 … `NSF12FunctionKey` 0xF70F | `kMenuF1Glyph` 0x6F … `kMenuF12Glyph` 0x7A |
  | `NSF13FunctionKey` 0xF710 … `NSF15FunctionKey` 0xF712 | 0x87 … 0x89 |
  | `NSF16FunctionKey` 0xF713 … `NSF19FunctionKey` 0xF716 | 0x8F … 0x92 |

  `SetMenuItemCommandKey(m, i, true, k)` sets the virtual key code and adds `kMenuItemAttrUseVirtualKey`. `GetMenuItemCommandKey(m, i, virtual, &k)` returns the character or the virtual key code, whatever the attribute says ("zero is a valid virtual keycode").
- **The matching key** of an item is: its virtual key code when it has `kMenuItemAttrUseVirtualKey`; else its command key character; else, when it has a glyph, the virtual key code the table above gives for that glyph, whatever character the event carries, or the character for Help and Forward Delete, which have no key code there (macOS 27), since "a menu item's glyph code is used for command key matching if the menu item does not have a command key character or virtual keycode". An item with none of these has no key.

### Submenus

- **By reference.** `SetMenuItemHierarchicalMenu(m, i, sub)` retains `sub`, releases the previous by-reference submenu and clears any submenu ID; NULL removes the submenu. The submenu is released when the item is deleted or `m` is destroyed. `GetMenuItemHierarchicalMenu` returns it, not retained.
- **By ID.** `SetMenuItemHierarchicalID(m, i, id)` (and `SetItemCmd(0x1B)`) records `id` (0 removes) and releases a by-reference submenu. `GetMenuItemHierarchicalMenu` then returns `GetMenuHandle(id)` ("The only case where GetMenuItemHierarchicalMenu will fail to return the item's submenu is when the submenu is specified by menu ID, but the submenu is not currently inserted in the menu bar"); NULL is a successful result.
- `SetMenuItemHierarchicalMenu` and `SetMenuItemHierarchicalID` leave the command key alone: `GetItemCmd` reports 0x1B while a submenu exists and the key again after it is removed.
- `GetMenuItemHierarchicalID` returns the recorded ID, or the menu ID of a by-reference submenu, or 0. `GetItemMark` on an item with a submenu by ID returns that ID (IM: "If this menu item has a submenu associated with it, the GetItemMark procedure returns the menu ID of the submenu"), and `SetItemMark` on such an item sets the ID (IM: "To set the submenu associated with this menu item, specify the menu ID of the submenu in the markChar parameter").
- **Parents.** `HIMenuCopyParents(m, &array)` returns a new array of the menus that hold `m` by reference in one of their items (the root menu included), in the order the references were made, or NULL when there are none.
- Circular submenus are the application's error (IM: "Do not define a 'circular' hierarchical menu"); every search below visits each menu at most once.

### Enabling

- **Items.** `EnableMenuItem(m, i)` clears `kMenuItemAttrDisabled`, `DisableMenuItem(m, i)` sets it, for any `i` ("even those with item numbers greater than 31"). `IsMenuItemEnabled(m, i)` reports the item's own state: "this function ignores the enable state of the menu when returning the enable state of a menu item".
- **The menu.** With item 0 they enable or disable the menu itself, and `IsMenuItemEnabled(m, 0)` reports it. The items keep their own states: enabling the menu "enables the menu title and all items in the menu that were not previously individually disabled".
- **All items.** `DisableAllMenuItems` and `EnableAllMenuItems` set every item's state and leave the menu's ("does not affect the state of the menu title"). `MenuHasEnabledItems` is true when any item is enabled, whatever the menu's state ("It will return true even if the menu title is disabled").
- **Icons.** `DisableMenuItemIcon`/`EnableMenuItemIcon` set and clear `kMenuItemAttrIconDisabled`; `IsMenuItemIconEnabled` reads it; the item itself is unaffected.
- **Choosable.** An item can be chosen when it is enabled, not a separator, not a section header, not hidden, its menu is enabled, and it has no submenu unless it has `kMenuItemAttrSubmenuParentChoosable`. During an app-modal state ([`carbon-windows.md`, Phase 3](carbon-windows.md#phase-3-tracking-zooming-modality-sheets-and-drawers-mouse-tracking-regions)) only items of the application menu can be chosen, a decision for "menus are disabled meanwhile".
- Enabling calls on a menu in the menu bar invalidate the menu bar ("Note that EnableMenuItem calls the InvalMenuBar function").

### Command IDs and searches

- **The search.** The command-ID calls take a starting menu, or NULL for "the root menu". The search visits a menu's items from first to last, and descends into an item's submenu (by reference, or by ID when that menu is in the menu list) right after the item, depth first, each menu once. From NULL it visits the root menu (whose items lead to the top-level menus), then the menus of the hierarchical portion of the menu list ("In Mac OS X 10.1 and later … this function also searches hierarchical menus"), then the [application menu](#the-application-menu).
- **Populate first.** Before `CountMenuItemsWithCommandID` and `GetIndMenuItemWithCommandID` search a menu, it gets `kEventMenuPopulate` with `kMenuContextCommandIDSearch` and `kEventParamMenuCommand` (CarbonEvents.h, kEventMenuPopulate).
- `CountMenuItemsWithCommandID(m, cmd)` counts every match. `GetIndMenuItemWithCommandID(m, cmd, n, &menu, &index)` returns the `n`-th (from 1), or `menuItemNotFoundErr` leaving the outputs alone.
- `EnableMenuCommand`, `DisableMenuCommand`, `IsMenuCommandEnabled`, `SetMenuCommandMark`, `GetMenuCommandMark`, `GetMenuCommandProperty`, `GetMenuCommandPropertySize`, `SetMenuCommandProperty` and `RemoveMenuCommandProperty` act on the first match ("If more than one item has this command ID, only the first will be …"). With no match: the first two do nothing, `IsMenuCommandEnabled` is false, the rest return `menuItemNotFoundErr`. `SetMenuCommandMark` uses the low byte of its `UniChar`.

### Properties and refcons

Item 0 is the menu itself ("Passing zero for the item number parameter indicates you'd like to attach the data to the menu itself").

- `SetMenuItemProperty` copies the bytes, replacing any property with the same creator and tag; `GetMenuItemProperty(…, bufferSize, &actual, buffer)` copies at most `bufferSize` bytes and stores the property's full size in `actual` (which may be NULL); `GetMenuItemPropertySize`; `RemoveMenuItemProperty`. A missing property is `menuPropertyNotFoundErr` (-5604). No creator is reserved, as for windows ([`carbon-ui.md`](carbon-ui.md#objects-and-references)), so `menuPropertyInvalidErr` is never returned, a decision.
- Attributes: `GetMenuItemPropertyAttributes`, `ChangeMenuItemPropertyAttributes(…, set, clear)`; 0 at creation; `kMenuPropertyPersistent` is stored and has no other effect ("currently has no effect on Mac OS X").
- `SetMenuItemRefCon`/`GetMenuItemRefCon` keep one value per item; the menu's refcon is item 0 of `Copy`/`SetMenuItemData`.

### Multiple attributes at once

`CopyMenuItemData(m, item, isCommandID, &data)` and `SetMenuItemData` read and write the fields named by `data.whichData`. With `isCommandID` the item is the first with that command ID, searched from `m` or NULL (`menuItemNotFoundErr` without one). Item 0 is the menu: then only `kMenuItemDataText`, `CFString`, `Enabled`, `Refcon`, `Attributes` (the `MenuAttributes`), `Properties` and `Font` apply.

- `kMenuItemDataText` writes a Pascal string into the buffer `data.text` points to; `kMenuItemDataCFString` returns a copy the caller releases. When both are asked for, only the format the text was last set in is returned and the other flag is cleared.
- `Mark`, `CmdKey` (the command key character, or 0), `CmdKeyGlyph`, `CmdKeyModifiers`, `Style`, `Enabled`, `IconEnabled`, `IconID` (the icon number), `IconHandle` (type and handle, not retained), `CommandID`, `TextEncoding`, `SubmenuID`, `SubmenuHandle` (not retained), `FontID`, `Refcon`, `Attributes`, `Indent`, `CmdVirtualKey`, `AttributedText` (a copy), `Font` (retained) read and write the fields of the [item table](#items).
- `Properties`: getting fills the given collection (or a new one when the field is NULL) with the item's properties, setting adds the collection's items as properties; collections are [`carbon-core.md`](carbon-core.md)'s.
- "If the caller requests data that does not exist … the corresponding bit in the whichData field will be cleared, and the field … set to zero": `SubmenuID` and `SubmenuHandle` without a submenu, `IconHandle` without a handle icon, `AttributedText` and `Font` when there are none, `CmdVirtualKey` without `kMenuItemAttrUseVirtualKey`, and the item-only flags for item 0.

### The menu list and the root menu

The menu bar is "also called the root menu". The current menu list has two portions:

- **The regular portion** is the current root menu's items: one item per top-level menu, holding the menu by reference. `InsertMenu` makes such an item with empty text; an item of the root menu whose text is empty shows, and reports through `CopyMenuItemTextAsCFString`, its submenu's title.
- **The hierarchical portion** is a list of menus kept with the root menu: menus inserted with `kInsertHierarchicalMenu` (-1) for use as submenus by ID and pop-up menus.

Each portion holds a reference to each of its menus.

- **`InsertMenu(m, beforeID)`**: with -1, appends `m` to the hierarchical portion unless it is already there. Otherwise inserts `m` into the regular portion before the first menu whose ID is `beforeID`, or, when `beforeID` is 0 or names no menu, at the end but before the Help menu (IM: "adds the new menu after all others (except before the Help, Keyboard, and Application menus)"); a menu already in the regular portion is left where it is ("If the menu is already in the current menu list … InsertMenu does nothing").
- **`DeleteMenu(id)`** removes the first menu with that ID from the hierarchical portion, or else from the regular portion ("first checks the submenu portion"), and releases it; no match does nothing.
- **`ClearMenuBar`** removes and releases every menu of both portions.
- **`GetMenuHandle(id)`** returns the first menu with that ID in the regular portion, else in the hierarchical portion, else NULL ("If the specified menu is not in the current menu list, GetMenuHandle returns NULL"). It is not retained.
- **`AcquireRootMenu`** returns the current root menu retained; there is always one, and the Menu Manager holds one reference to it while it is current. **`SetRootMenu(m)`** retains `m`, releases the previous root and makes `m` current; the hierarchical portion is the one kept with `m` (empty for a menu that was never a root: "If a newly created menu is passed to SetRootMenu, the hierarchical menulist is cleared").
- **Menu bar handles.** `GetMenuBar` returns a new handle in the layout of Menus.h, native byte order: a `MenuBarHeader` (6 bytes: `lastMenu` = 6 × the number of regular menus, `lastRight` 0, `mbResID` 0), one `MenuBarMenu` (6 bytes: the `MenuRef`, `menuLeft` 0) per regular menu in order, an `HMenuBarHeader` (6 bytes: `lastHMenu` = 6 × the number of hierarchical menus, `menuTitleBits` NULL), and one `HMenuBarMenu` (6 bytes: `MenuRef`, `reserved` 0) per hierarchical menu. `lastMenu` and `lastHMenu` are "offset in bytes from the start of the header to the last menu". The handle holds a reference to each menu.
- **`SetMenuBar(h)`** makes the current root's regular portion the regular menus of `h` and its hierarchical portion the hierarchical menus of `h`, retaining the new menus before releasing the old ones, and invalidates the menu bar. The handle is not consumed ("SetMenuBar doesn't copy the menu structures, just the menu list").
- **`DuplicateMenuBar(h, &copy)`** copies the handle and retains each menu ("so that the refcounts of the menus in the menubar handle can be incremented"). **`DisposeMenuBar(h)`** releases each menu and disposes of the handle. A NULL or too-short handle is `paramErr`.
- Every change to the regular portion, or to the title, title icon, enable bit or `kMenuAttrHidden` of a top-level menu, [invalidates the menu bar](#drawing-and-invalidation).

### The application menu

The Menu Manager makes one more menu at startup, the **application menu**: on Mac OS X "the system automatically adds additional menu items to the end of the Application menu at run time (Services, Hide, Hide Others, Show All, and Quit)" and "also adds a Preferences menu item", which applications reach by command ID ("Pass NULL for the menu reference and 'quit' for the command ID"; QA1079: `EnableMenuCommand(NULL, kHICommandPreferences)`). It has menu ID 0 and these items, a decision for the details:

| # | Text | Command | Key | State |
|---|---|---|---|---|
| 1 | `Preferences…` | `kHICommandPreferences` | `,` | disabled (QA1079: it must be enabled) |
| 2 | separator | | | |
| 3 | `Hide ` + name | `kHICommandHide` | `H` | |
| 4 | `Hide Others` | `kHICommandHideOthers` | `H`, Option | |
| 5 | `Show All` | `kHICommandShowAll` | | |
| 6 | separator | | | |
| 7 | `Quit ` + name | `kHICommandQuit` | `Q` | |

The name is the main bundle's `CFBundleName`, else the executable's name. The application menu is not an item of the root menu, so `CountMenuItems(AcquireRootMenu())` counts only the application's own menus; it is searched by command ID and command key from NULL, after the menu list. Applications may change its items like any menu's. Services is not one of its items; window sessions add the host's Services menu to the mirrored application menu ([Host mapping](#host-mapping)).

**The application's first menu.** When the first top-level menu of the root menu is an Apple menu (its title is the single Mac Roman character 0x14, or U+F8FF) or comes from a nib menu bar (IB's Application menu), it is the guest part of the application menu: the host shows its items above the application menu's items, and it has no title of its own in the host's menu bar. Otherwise it is an ordinary menu. It stays an ordinary top-level menu for every Menu Manager call.

### Drawing and invalidation

- **The menu bar.** Each root menu has an invalid flag. `InvalMenuBar` sets it, and so does every change listed under [the menu list](#the-menu-list-and-the-root-menu) ("most Menu Manager calls that affect the menu bar call InvalMenuBar before returning"). `IsMenuBarInvalid(root)` reads it (NULL: the current root). `DrawMenuBar` brings the host menu bar up to date now and clears it; otherwise the event loop does so when it is next [idle](#enabling-events) ("redrawn the next time through the event loop"). Headless there is nothing to draw; the flag is cleared all the same.
- **Items.** `InvalidateMenuItems(m, first, n)` sets the invalid flag of items `first` … `first + n − 1` (`menuItemNotFoundErr` when `first` is 0 or past the end; the range stops at the last item). Changing an item through the Menu Manager while its menu is open sets its flag ("Menu items are automatically invalidated when their contents are changed using Menu Manager APIs while the menu is open"). `IsMenuItemInvalid` reads it. `UpdateInvalidMenuItems(m)` redraws the invalid items of an open menu (mirrors them to the host in window sessions) and clears every flag of `m`, open or not.
- **`FlashMenuBar`** and **`SetMenuFlashCount`** have nothing to show on Mac OS X ([Trivial](#trivial)).

### Menu size

- `CalcMenuSize(m)` sends `kEventMenuCalculateSize` to `m` (not propagated; `kEventParamDirectObject`, and `kEventParamControlRef` with the content view for HIView-based menus or `kEventParamGDevice` and `kEventParamAvailableBounds` for MDEF menus); the menu's built-in handler puts the definition's size in `kEventParamDimensions` (`typeHISize`); handlers may change it after `CallNextEventHandler`. The menu's width and height become the result, rounded, and the size becomes valid.
- **The standard definition's size** (a decision, used headless and in window sessions): each shown item is 19 points tall and hidden items take no space, so the height is 19 × the shown items; the width is 40 + the widest shown item's text in the host's menu font (`[NSFont menuFontOfSize:0]`, or the menu's or item's font), + 40 when that item has a command key, + 20 when it has a submenu, at least 60. Items with `kMenuItemAttrCustomDraw` are measured with `kEventMenuMeasureItemWidth` and `kEventMenuMeasureItemHeight` sent to the menu (not propagated; standard values when unhandled).
- MDEF menus answer through `kMenuSizeMsg` ([Phase 5](#phase-5-custom-menu-definitions-and-menu-views)).
- The size is invalid at creation and after any change that can affect it (items added, removed, shown or hidden; text, font, command key, icon, indent or submenu changes) and after `InvalidateMenuSize`; `IsMenuSizeInvalid` reports it. `SetMenuWidth`/`SetMenuHeight` store a value; -1 makes the size invalid ("The pre-Carbon technique … set the width and height to -1 … still works"). `GetMenuWidth`/`GetMenuHeight` return the stored values without recalculating. Before a menu is opened, its size is calculated when invalid.

### Menu events

Menu events are sent synchronously from inside the call that causes them ([`carbon-ui.md`, "Event targets and handlers"](carbon-ui.md#event-targets-and-handlers)).

- **Targets.** Unless noted, an event goes to the menu's target and propagates from there to the user focus target ("It is sent first to the menu specified in the direct object parameter, if any, and then to the user focus target"; [amendment 1](#proposed-amendments-to-the-shared-model)). `kEventMenuBeginTracking`, `EndTracking`, `ChangeTrackingMode`, `Opening`, `Closed`, `TargetItem`, `Populate` and `Dispose` are "sent to all handlers registered for it" (`kEventTargetSendToAllHandlers` along that path): every handler runs whatever the others return; a `userCanceledErr` from any handler of `BeginTracking` or `Opening` cancels. `kEventMenuMatchKey` goes only to the menu, and only when the menu's own target has a handler for it. `kEventMenuCalculateSize`, `MeasureItemWidth`, `MeasureItemHeight`, `DrawItem` and `DrawItemContent` go only to the menu. `kEventMenuEnableItems`, `kEventCommandUpdateStatus` and `kEventCommandProcess` propagate normally and their results count.
- **Parameters.** `kEventParamDirectObject` is the menu (`typeMenuRef`); for `BeginTracking`, `EndTracking` and `ChangeTrackingMode` it is the root of the session. `kEventParamMenuContext` (`typeUInt32`) is in every menu and menu-command event. `BeginTracking` has `kEventParamCurrentMenuTrackingMode` (`typeMenuTrackingMode`, `kMenuTrackingModeMouse`); `EndTracking` has `kEventParamMenuDismissed` (`typeUInt32`); `Opening` has `kEventParamMenuFirstOpen` (`typeBoolean`); `TargetItem` has `kEventParamMenuItemIndex` (`typeMenuItemIndex`) and `kEventParamMenuCommand` (`typeMenuCommand`); `EnableItems` has `kEventParamEnableMenuForKeyEvent` (`typeBoolean`); `MatchKey` has `kEventParamEventRef`, `kEventParamMenuEventOptions` and, on return, `kEventParamMenuItemIndex`.
- **Context flags** (CarbonEvents.h):

  | Situation | Root events | A top-level menu | A submenu |
  |---|---|---|---|
  | Menu bar tracking (`MenuSelect`, the host menu bar, the `menu:` action) | `MenuBarTracking`, `MenuBar` | `MenuBarTracking`, `MenuBar`, `PullDown` | `MenuBarTracking`, `MenuBar`, `Submenu` |
  | Pop-up tracking (`PopUpMenuSelect`) | `PopUpTracking`, `PopUp` | (the pop-up is the root) | `PopUpTracking`, `Submenu` |
  | Contextual menu (`ContextualMenuSelect`) | `PopUpTracking`, `ContextualMenu`, `PopUp` | | `PopUpTracking`, `ContextualMenu`, `Submenu` |
  | Command-key matching | | `KeyMatching`, `MenuBar`, `PullDown` | `KeyMatching`, `Submenu`, plus `MenuBar` when reached from the menu bar |
  | Idle enabling | | `MenuEnabling`, `MenuBar`, `PullDown` | |
  | Command-ID search | | `CommandIDSearch`, plus `MenuBar` for menus reached from the root | |

  A pop-up's own events carry `kMenuContextPopUp`; the hierarchical-portion and application menus searched from NULL carry `MenuBar` and `PullDown`, a decision.

### Tracking sessions

`MenuSelect`, `PopUpMenuSelect` and `ContextualMenuSelect` run a **tracking session** over the [model layout](#the-model-layout) with [`carbon-ui.md`'s tracking loop](carbon-ui.md#input-state-and-tracking): they take mouse events from the queue, move the input state, and finish on a mouse-up or when the button is up with nothing queued (finishing at the current pointer). Keyboard events stay queued. In window sessions, `PopUpMenuSelect` and `ContextualMenuSelect` show the menu with AppKit instead ([Host mapping](#host-mapping)); `MenuSelect` uses a [pending host choice](#host-mapping) when there is one. Sessions do not nest: a call made while one runs returns 0 (`userCanceledErr` for `ContextualMenuSelect`).

1. **Begin.** `kEventMenuBeginTracking` to the root (the current root menu for `MenuSelect`, the pop-up for the others). Cancelled: return 0, nothing else is sent.
2. **Open** a menu (the pop-up at once; a top-level menu when the pointer is over its title; a submenu when the pointer is over its parent item): if this is its first opening in the session, `kEventMenuPopulate`; then `kEventMenuOpening` with the first-open flag (cancelled: the menu does not open); then, on the first opening, `kEventMenuEnableItems` with `kEventParamEnableMenuForKeyEvent` false and, unless a handler handled it, `kEventCommandUpdateStatus` for each item ([Enabling events](#enabling-events)); then the size is calculated if invalid. Opening a top-level menu first closes the open menus; opening a submenu first closes the open submenus that are not its ancestors. This is the documented order: Populate is "sent just before kEventMenuOpening"; EnableItems "is sent immediately after kEventMenuOpening, once per menu per menu tracking session".
3. **Track.** For the starting point and after each mouse event: when the pointer is over a title, that menu is opened; over a shown item of an open menu, that item is the item under the pointer, and when it has a submenu that submenu is opened; elsewhere no item is under the pointer, and the open menus stay open. Each time the item under the pointer changes to a new item, `kEventMenuTargetItem` goes to its menu with its index and command ID ("sent for both enabled and disabled items"); moving onto a title sends it to that title's menu with index 0 and command 0, before the menu opens ("also sent when the mouse is over a menu title").
4. **Finish** on release. The chosen item is the item under the pointer if it [can be chosen](#enabling); otherwise there is none. `MenuChoice` afterwards returns the deepest open menu's ID in the high word and the item under the pointer (0 when the pointer was over a title or outside every menu) in the low word, chosen or not.
5. **Close.** `kEventMenuClosed` to each open menu, deepest first. Then `kEventMenuEndTracking` with the dismissal reason (`kHIMenuDismissedBySelection` with a choice, `kHIMenuDismissedByMouseUp` without, or the `CancelMenuTracking` reason) to the root, then to each other menu opened during the session in the order of their first opening ("sends kEventMenuEndTracking to every menu that was opened during the session, in addition to the root menu"), each with the root as direct object.
6. **Command.** With a choice, `kEventCommandProcess` goes to the chosen item's menu with an `HICommand` (`kHICommandFromMenu`, the item's command ID, the menu, the index), `kEventParamMenuContext` (as for the menu in the table above) and `kEventParamKeyModifiers` (the input state). When a handler handles it, the call returns 0 ("if … you return noErr for command events sent in response to a menu selection from a popup button, the Menu Manager will return zero from PopUpMenuSelect"). Otherwise it returns the menu ID in the high word and the item in the low word.
7. **Hilite.** For `MenuSelect` with a non-zero result, the title of the top-level menu leading to the chosen item stays hilited and `LMGetTheMenu` returns the chosen item's menu ID ("If the user chooses an item from a submenu, TheMenu contains the menu ID of the submenu"); otherwise no title is hilited and `LMGetTheMenu` is 0.

**`CancelMenuTracking(root, immediate, reason)`** during a session with that root ends it after the current handler returns, with no further steps: no item is chosen, the open menus close (a menu whose `kEventMenuOpening` was not cancelled is open), `EndTracking` carries `reason`, or `kHIMenuDismissedByCancelMenuTracking` for 0, queued mouse events stay queued, and the session's call returns 0. With no such session it returns `noErr` and does nothing, a decision.

**During a session**, `GetMenuTrackingData(m, &data)` describes the open menu `m` (NULL: the deepest open menu): `menu`, `itemSelected` (the item under the pointer if it can be chosen, else 0), `itemUnderMouse`, `itemRect` (its row in the model layout, global coordinates) and `virtualMenuTop`/`virtualMenuBottom` (the frame's top and bottom); a menu that is not open is `menuNotFoundErr` (-5620). `GetMenuType(m, &type)` gives `kThemeMenuTypePullDown` for an open top-level menu, `kThemeMenuTypePopUp` for an open pop-up root and `kThemeMenuTypeHierarchical` for an open submenu, and `menuNotFoundErr` for a menu that is not open. `HIMenuSetSelection(m, type, item)` on an open menu makes `item` the item under the pointer (with `kEventMenuTargetItem`); on a closed menu it is remembered and applied when the menu next opens; `menuItemNotFoundErr` for a bad item.

#### The model layout

Headless, and for `MenuSelect` without a pending host choice in window sessions, menus are laid out by this model, a decision; it is never drawn.

- **The menu bar** is the global rectangle from (0, 0) to (`GetMBarHeight()`, the main display's width): 22 points headless.
- **Titles.** The root menu's top-level menus without `kMenuAttrHidden` take 100-point slots in order: the *k*-th (from 0) spans h from 100*k* to 100*k* + 100.
- **Frames.** A top-level menu opened from slot *k* has its frame's top-left at (`GetMBarHeight()`, 100*k*). A submenu's frame starts at its parent's frame's right edge, level with the parent item's row. A pop-up's frame is placed so that the row of item `popUpItem` (item 1 when 0, or when it is not shown) has its top-left at (`top`, `left`); nothing is moved to fit the screen. A frame is `GetMenuWidth` wide and has one 19-point row per shown item from its top.
- **MDEF menus** are placed the same way but answer which item is where through `kMenuFindItemMsg` ([Phase 5](#phase-5-custom-menu-definitions-and-menu-views)).

### Command keys

**Matching** a keyboard event against menus (`MenuKey`, `MenuEvent`, `IsMenuKeyEvent` and the dispatcher below) visits menus in this order: from NULL, the top-level menus of the root menu from last to first ("The MenuKey function scans the menus from right to left"), then the hierarchical portion in list order ("If it doesn't find one there, it searches the submenu portion"), then the application menu; within the search, after a menu, its submenus in item order, depth first, each menu once (unless `kMenuEventDontCheckSubmenus`). From a starting menu: that menu and its submenus.

For each menu visited:

1. `kEventMenuPopulate` with `kMenuContextKeyMatching` ("sent by the Menu Manager before it searches a menu for a matching command key").
2. If the menu's target has a `kEventMenuMatchKey` handler: `noErr` makes `kEventParamMenuItemIndex` the match, accepted as it is ("a handler for kEventMenuMatchKey is expected to determine on its own whether a matching menu item is enabled"); `menuItemNotFoundErr` means no match in this menu; any other result falls through to step 3.
3. The default match is the first item, top to bottom, that is shown (or hidden with `kMenuItemAttrDynamic` or `kMenuItemAttrIncludeInCmdKeyMatching`), not a separator, and whose [matching key](#keyboard-equivalents) and modifiers match the event: the item's virtual key code equals the event's key code (with `kMenuItemAttrUseVirtualKey`), or its key character equals a character of the event ignoring case (Mac Roman letters compared through their uppercase forms: "does not distinguish between uppercase and lowercase letters"); and the event's Shift, Option, Control and Command keys are exactly the item's (Command unless `kMenuNoCommandModifier`). The characters of an event are the one it carries and, when it has a key code, those the key types in the current layout alone, with Command, with the held Shift and Option, and with Option but not Shift (macOS 27: Command-Option-K carries U+02DA and matches K with Option). A character that Shift, Option or both make also matches without the modifiers that made it (Shift with the = key chooses Command-+), unless the key types the same character alone or Shift only makes a capital letter; an item found this way is used only when no searched item matches with all the modifiers. An auto-repeat event matches only items with `kMenuItemAttrAutoRepeat`.
4. An item found by step 3 is brought up to date: with `kMenuItemAttrUpdateSingleItem`, only `kEventCommandUpdateStatus` for it; otherwise `kEventMenuEnableItems` (`kEventParamEnableMenuForKeyEvent` true) to its menu and, unless handled, `kEventCommandUpdateStatus` for each item ("Before returning this item, the Menu Manager sends a kEventMenuEnableItems event to the menu containing the item, and a kEventCommandUpdateStatus event to each item"). Then, unless `kMenuEventIncludeDisabledItems`, an item that [cannot be chosen](#enabling) is passed over and the search goes on.

The first match with all the modifiers ends the search. A match hilites the title of the top-level menu leading to it, and `LMGetTheMenu` is the match's menu ID, unless `kMenuEventQueryOnly`.

- **`MenuKey(ch)`** matches `ch` as a Command-key character with no other modifiers and no key code ("in the MenuKey case, no virtual keycode … or key modifiers … will be available"; MenuEvent "supports the Shift, Option, and Control modifier keys in addition to the Command key"), and returns `(menuID << 16) | item`, or 0. Characters 0x1B through 0x20 return 0 at once ("MenuKey ignores these character codes"). The event in `kEventParamEventRef` of `MatchKey` is a raw key-down made from `ch`.
- **`MenuEvent(&event)`** matches a `keyDown` or `autoKey` record (character in bits 0–7 of `message`, key code in bits 8–15, `modifiers`), and returns the same value; other records return 0.
- **`IsMenuKeyEvent(start, event, options, &menu, &item)`** matches a `kEventRawKeyDown` or `kEventRawKeyRepeat` event (`kEventParamKeyMacCharCodes`, `kEventParamKeyCode`, `kEventParamKeyModifiers`) and returns true with the menu and item; other events are false.
- None of them sends `kEventCommandProcess`.

**The event dispatcher** matches command keys itself ("the Carbon event system will attempt to match command keys against the available menus before returning the keyboard event to your application via WaitNextEvent"): when the event dispatcher target dispatches a `kEventRawKeyDown` or `kEventRawKeyRepeat` whose modifiers include `cmdKey`, or when any searched item has `kMenuNoCommandModifier`, it first matches the event from NULL as `IsMenuKeyEvent` does. On a match it sends `kEventCommandProcess` to the item's menu (with the matched menu's command-key context from the table, and the key modifiers), and then unhilites the title. A handled command handles the key event: it goes no further and `WaitNextEvent` does not return it. An unhandled one leaves the key event to continue to the user focus target as usual, and, unhandled there, to be returned by `WaitNextEvent` ("in that case, the command key event will be returned from WaitNextEvent or ReceiveNextEvent as normal, and you can set up your menus before calling MenuKey").

### Enabling events

- **`kEventMenuEnableItems`** is sent before a menu first opens in a session, before command-key matching, and at idle. When no handler handles it, the Menu Manager sends **`kEventCommandUpdateStatus`** for each item of the menu that is not a separator, in order, each with an `HICommand` (`kHICommandFromMenu`, the item's command ID, the menu, the index) and the same `kEventParamMenuContext` (a default behaviour, not a handler: "You will receive a separate UpdateStatus event for each menu item in a menu"). They go to the menu and propagate to the user focus target, so "an event handler associated with the application event target … while a handler associated with an individual window" can each answer.
- **Automatic disabling.** An item with `kMenuItemAttrAutoDisable` whose `kEventCommandUpdateStatus` no handler handled is disabled ("A return value from any handler of any value other than eventNotHandledErr will prevent automatic disabling"); a handled one keeps whatever state the handler left. After a menu's enabling, a menu with `kMenuAttrAutoDisable` is enabled when `MenuHasEnabledItems` and disabled otherwise ("The menu title is automatically disabled when all items are disabled").
- **Idle enabling.** A menu needs enabling after `InvalidateMenuEnabling(m)` (NULL: every top-level menu), after it is inserted into the menu bar, and, for every top-level menu, whenever a user input event is dispatched, the user focus changes or the active window changes ("The Carbon Event Manager will automatically invalidate the enable state of all top-level menus when a user event is dispatched, the user focus changes, or the active window changes"). A pass with `kEventParamEnableMenuForKeyEvent` false (an opening in a session, or an idle pass) clears the need. When `RunApplicationEventLoop`, `RunCurrentEventLoop`, `ReceiveNextEvent`, `WaitNextEvent`, `GetNextEvent` or `RunAppModalLoopForWindow` finds no event to return (before waiting, or before returning a timeout), each menu that needs enabling gets `kEventMenuEnableItems` with `kMenuContextMenuEnabling` and `kEventParamEnableMenuForKeyEvent` false, and the steps above. The menu bar's invalid flag is acted on at the same point. Tracking loops are not idle points.

### Commands

- **From menus**, `kEventCommandProcess` is sent to the item's menu and propagates to the user focus target and the application ([amendment 1](#proposed-amendments-to-the-shared-model)), so window and application handlers see menu commands ("To respond to events from menus, you should install your command event handler at the window or application level"). `ProcessHICommand` with `kHICommandFromMenu` does the same ([`carbon-windows.md`, Phase 2](carbon-windows.md#phase-2-drawing-updates-and-the-classic-event-manager)).
- Every menu choice sends it, with command 0 for items without a command ID ("if the menu item does not have a command ID, the commandID field of the HICommand parameter will be zero, but the event will still contain a valid MenuRef and MenuItemIndex").
- **Unhandled commands** reach the application's built-in handlers ([amendment 3](#proposed-amendments-to-the-shared-model)): `kHICommandQuit`, `kHICommandHide`, `kHICommandHideOthers`, `kHICommandShowAll`, `kHICommandClose` as today; `kHICommandPreferences` sends a `kCoreEventClass`/`kAEShowPreferences` Apple event to the installed handlers (QA1079: "if you do not handle Carbon events, an AppleEvent handler must be provided for the pair kCoreEventClass / kAEShowPreferences"); `kHICommandAppHelp` on the Help menu ([Phase 3](#phase-3-the-help-manager)).

### Host mapping

AppKit shows the menu bar and menus ([`carbon-ui.md`, "Host mapping"](carbon-ui.md#host-mapping)). The Menu Manager's model is authoritative; AppKit shows a mirror of it.

- **The mirror.** In window sessions each menu reachable from the current root menu (and each pop-up being shown) has an `NSMenu`, kept up to date from the model: item titles (text, or the attributed text), enabled state (an item is enabled when it can be chosen), marks (`state` for the check mark, else the mark character as the item's `onStateImage`), key equivalents for display (the key character, or the glyph's character, with modifiers mapped to `NSEventModifierFlag…`), hidden items, separators, indent (`indentationLevel`), icons (made into `NSImage`s), help tags (`toolTip`), and submenus. The mirror becomes `[NSApp mainMenu]` when the guest first changes the menu bar through the Menu Manager, or when a Carbon event loop first runs while AppKit has no main menu. Its first item is the application menu: the guest part (see [The application menu](#the-application-menu)), then the application menu's items, with the host's Services menu (`[NSApp servicesMenu]`) inserted after Preferences. Top-level menus with `kMenuAttrHidden` have no title in the host's menu bar. Headless there is no mirror (No host side effects).
- **Updates.** The mirror of a menu is updated when the event loop is idle and the menu bar is invalid, at `DrawMenuBar` and `UpdateInvalidMenuItems`, and when AppKit is about to show the menu.
- **Host tracking.** While AppKit tracks the menu bar (inside the event loop's host-event pump, on the guest's thread), its notifications drive the session's events synchronously, so handlers can update menus before they are shown: the first menu opening begins a session (`kEventMenuBeginTracking` to the root); `menuNeedsUpdate:`/`menuWillOpen:` open a menu (`Populate`, `Opening`, `EnableItems`, `UpdateStatus` as in [step 2](#tracking-sessions)), after which the mirror of that menu is refreshed; `menu:willHighlightItem:` sends `kEventMenuTargetItem`; `menuDidClose:` sends `kEventMenuClosed`; the end of tracking sends `kEventMenuEndTracking` once.
- **Host choices.** When the user chooses an item, its action posts a `kEventCommandProcess` for it (an `HICommand` from the menu, `kEventParamMenuContext`, `kEventParamKeyModifiers`) with `kEventParamPostTarget` set to the item's menu, so the event dispatcher sends it to that menu when the event is dispatched (`dispatch_destination` already honours `kEventParamPostTarget` for every class, which is how control commands are posted today), and with a private parameter that marks it as a host choice. Guest event loops that dispatch events get menu commands as before, now with the `MenuRef` and index.
- **The classic replay.** A classic program learns of a choice through `MenuSelect`. When a command marked as a host choice is dispatched and not handled, and the item is not in the application menu, the dispatcher arms the choice as **pending** and posts a `kEventMouseDown` at the centre of the top-level menu's title slot in the [model layout](#the-model-layout) (v = half the menu bar height), with the input state's modifiers. `WaitNextEvent` returns it as a `mouseDown`, `FindWindow` reports `inMenuBar`, and `MenuSelect` called while the choice is pending returns it at once, as the result of [step 6](#tracking-sessions) with the title hilited, sending no events (they were sent during the host's tracking). The standard application handler of `RunApplicationEventLoop` does the same with the mouse-down. A pending choice is dropped when another user input event leaves the queue after the replayed mouse-down.
- **Command keys.** The key-down reaches the guest as a Carbon event and the [dispatcher](#command-keys) matches it; the event pump does not call `performKeyEquivalent:` while the main menu is the mirror. AppKit still chooses items of the mirror by key, although the mirrored menus answer `menuHasKeyEquivalent:forEvent:target:action:` with NO. Its choice is dropped when the key matches the item by the rules above, and becomes a command otherwise. Menus of Cocoa guests are AppKit's and keep today's behaviour.
- **Pop-up and contextual menus** in window sessions are shown with `-[NSMenu popUpMenuPositioningItem:atLocation:inView:]` at the global point, with the same notifications driving the session's events; the call returns the choice made, after sending `kEventCommandProcess` as in [step 6](#tracking-sessions).
- **Menu bar visibility.** `HideMenuBar` and `ShowMenuBar` set the model's visibility, and in window sessions `[NSMenu setMenuBarVisible:]`; each change sends `kEventMenuBarHidden` or `kEventMenuBarShown` to the application target ("calling this function causes the kEventMenuBarHidden event to be sent to the application target"). The menu bar is visible when `HideMenuBar` has not hidden it and the system UI mode is not `kUIModeAllHidden` or `kUIModeAllSuppressed`; `IsMenuBarVisible` reports that. `GetMBarHeight` is the host's menu bar height in window sessions (`[[NSApp mainMenu] menuBarHeight]`) and 22 headless (the window family's decision).
- **Scripted input** ([`carbon-ui.md`, "Headless observability and input"](carbon-ui.md#headless-observability-and-input), [amendment 5](#proposed-amendments-to-the-shared-model)):
  - `menu:File/Open` resolves the path against the Menu Manager's menus when the guest has a Menu Manager menu bar: titles of top-level menus, then item texts (the application menu as the first title, under the name `Application` or the application's name), with today's matching rules (case, trailing ellipses, unique prefix). It then does what a user's choice does: a session with `Begin`, the opening sequence for each menu on the path and `TargetItem` for each item, `Closed` and `EndTracking`, and, when the item can be chosen, the host choice above; a disabled item is logged and only the session's events are sent. `menu:?` runs the enabling sequence of every menu and lists each item path with `(disabled)` as today. Without a Menu Manager menu bar (Cocoa guests), today's `NSMenu` path is used.
  - `command:XXXX` posts the host choice of the first item with that command ID (searched from NULL), enabled or not; with no such item it posts a `kEventCommandProcess` with attributes 0 to the user focus target.
  - Headless `click`, `down`, `move` and `up` actions at points in the menu bar become Carbon mouse events posted at those global points, like actions on Carbon windows, so classic programs track them with the model layout.

### Help tags

- **Content** is an `HMHelpContentRec` (version, hot rectangle in global coordinates, tag side, minimum and maximum content). `HMSetControlHelpContent`, `HMSetWindowHelpContent` and `HMSetMenuItemHelpContent` (item 0: the menu title) keep a copy: CFString contents (`kHMCFStringContent`, `kHMCFStringLocalizedContent`) are retained and released when replaced or when the object is destroyed ("The string is automatically retained by the Help Manager … and automatically released when the control/window/menu is destroyed"); a TextEdit handle is not owned; NULL removes the content. An unknown minimum content type is `errHMIllegalContentForMinimumState` (-10980), an unknown maximum type `errHMIllegalContentForMaximumState` (-10981), and nothing changes. The getters copy the record back (strings not retained); with no content they return `noErr` and a record of version `kMacHelpVersion`, an empty rectangle, `kHMDefaultSide` and `kHMNoContent` twice, a decision.
- **Callbacks.** `HMInstall…ContentCallback` keeps one UPP per control, window, menu title and menu (for its items); NULL removes it; `HMGet…ContentCallback` returns it or NULL.
- **Global state.** `HMAreHelpTagsDisplayed` is true at start ("Help tags are enabled by default"); `HMSetHelpTagsDisplayed` changes it for this application. The tag delay is 1500 at start ("by default, 1.5 seconds"; positive values are milliseconds, negative ones microseconds); `HMSetTagDelay` stores any value and `HMGetTagDelay` returns it.
- **Automatic tags** (Providing Help Tags, "How Help Tags Operate"): each user input event that leaves the queue hides the current tag. A mouse-moved event also starts a timer of the tag delay. When it fires, with tags displayed, the element under the pointer is found: a menu item or title being tracked, else the deepest view under the pointer and its superviews (controls specification), else the window under the pointer (`FindWindow`). For that element, its callback (if any) is called with `kHMSupplyContent`; `kHMContentNotProvided` falls back to the element's own content, and for views continues up the embedding hierarchy unless `kHMContentNotProvidedDontPropagate`. An empty hot rectangle becomes the element's bounds in global coordinates; the tag is shown only when the pointer is inside the hot rectangle. The maximum content is used while the Command key is down, when it is not `kHMNoContent`. Text comes from the content type: the CFString; `CFCopyLocalizedString` of the key from the main bundle; the Pascal string; `'STR#'` (`GetIndString`), `'STR '` or `'TEXT'` resources; the TextEdit handle's text. When a tag whose content came from a callback is hidden, the callback is called with `kHMDisposeContent`.
- **Showing a tag** in window sessions is a borderless help-level window with the text, placed by `tagSide` relative to the hot rectangle (`kHMDefaultSide` below it, centred: "By default, help tags are displayed below the hot rectangle, centered horizontally"; the script-aligned sides are the left-aligned ones). Headless, the current tag is kept in the model and never drawn. Menu items in the mirror carry their minimum content as `toolTip`; menu callbacks are called with `kHMSupplyContent` and then `kHMDisposeContent` when the mirror is refreshed.
- **`HMDisplayTag(&content)`** shows a tag now, with a copy of the content, whether or not tags are displayed, a decision; NULL or an empty hot rectangle is `paramErr` ("you must provide a hot rectangle … you cannot supply an empty rectangle"). It hides on the next user input or `HMHideTag`. **`HMHideTag`** and **`HMHideTagWithOptions`** hide the current tag and return `noErr`, also when there is none; in window sessions `HMHideTagWithOptions` without `kHMHideTagImmediately` hides after 0.75 seconds.
- **The Help menu.** `HMGetHelpMenu(&menu, &first)` makes the Help menu the first time: menu ID `kHMHelpMenuID` (-16490), title `Help`, inserted at the end of the menu bar. When the main bundle's `Info.plist` has `CFBundleHelpBookName`, it has one item, the application's name + ` Help`, command `kHICommandAppHelp`, key `?`; the Help menu's built-in handler answers that command by opening the help book in window sessions (`AHGotoPage` with NULL book and path, which opens the main page of the bundle's book) and does nothing else headless. `first` is the number of items + 1. Later calls return the same menu.

## Phases

The phases go from what nearly every Carbon program calls to what few do. Each lists its functions by class; the lists name every missing and host-exported function of the tier-2 list once.

### Phase 1: menus, items and the menu list

**Behaviour** (100): `CreateNewMenu`, `NewMenu`, `DisposeMenu`, `ReleaseMenu`, `RetainMenu`, `IsValidMenu`, `DuplicateMenu`, `GetMenuTitle`, `SetMenuTitle`, `CopyMenuTitleAsCFString`, `SetMenuTitleWithCFString`, `SetMenuTitleIcon`, `GetMenuTitleIcon`, `GetMenuAttributes`, `ChangeMenuAttributes`, `CalcMenuSize`, `InvalidateMenuSize`, `IsMenuSizeInvalid`, `HIMenuSetFont`, `HIMenuCopyFont`, `HIMenuCopyParents`, `CountMenuItems`, `AppendMenu`, `InsertMenuItem`, `AppendMenuItemText`, `InsertMenuItemText`, `AppendMenuItemTextWithCFString`, `InsertMenuItemTextWithCFString`, `DeleteMenuItem`, `DeleteMenuItems`, `CopyMenuItems`, `SetMenuItemText`, `GetMenuItemText`, `SetMenuItemTextWithCFString`, `CopyMenuItemTextAsCFString`, `HIMenuSetAttributedItemText`, `HIMenuCopyAttributedItemText`, `SetMenuItemTextEncoding`, `GetMenuItemTextEncoding`, `GetMenuItemAttributes`, `ChangeMenuItemAttributes`, `EnableMenuItem`, `DisableMenuItem`, `IsMenuItemEnabled`, `EnableAllMenuItems`, `DisableAllMenuItems`, `MenuHasEnabledItems`, `EnableMenuItemIcon`, `DisableMenuItemIcon`, `IsMenuItemIconEnabled`, `CheckMenuItem`, `SetItemMark`, `GetItemMark`, `SetItemStyle`, `GetItemStyle`, `SetItemCmd`, `GetItemCmd`, `SetItemIcon`, `GetItemIcon`, `SetMenuItemIconHandle`, `GetMenuItemIconHandle`, `SetMenuItemCommandKey`, `GetMenuItemCommandKey`, `SetMenuItemCommandID`, `GetMenuItemCommandID`, `SetMenuItemHierarchicalMenu`, `GetMenuItemHierarchicalMenu`, `SetMenuItemHierarchicalID`, `GetMenuItemHierarchicalID`, `CountMenuItemsWithCommandID`, `GetIndMenuItemWithCommandID`, `EnableMenuCommand`, `DisableMenuCommand`, `IsMenuCommandEnabled`, `SetMenuCommandMark`, `GetMenuCommandMark`, `GetMenuCommandProperty`, `GetMenuCommandPropertySize`, `SetMenuCommandProperty`, `RemoveMenuCommandProperty`, `GetMenuItemProperty`, `GetMenuItemPropertySize`, `SetMenuItemProperty`, `RemoveMenuItemProperty`, `GetMenuItemPropertyAttributes`, `ChangeMenuItemPropertyAttributes`, `CopyMenuItemData`, `SetMenuItemData`, `GetMenu`, `GetNewMBar`, `GetMenuBar`, `SetMenuBar`, `DuplicateMenuBar`, `DisposeMenuBar`, `InsertMenu`, `DeleteMenu`, `ClearMenuBar`, `GetMenuHandle`, `AcquireRootMenu`, `SetRootMenu`.
**Documented failure** (6): `GetMCInfo`, `SetMCInfo`, `DisposeMCInfo`, `GetMCEntry`, `SetMCEntries`, `DeleteMCEntries` (see [Documented failures](#documented-failures)).
**Trivial** (21): `GetMenuRetainCount`, `GetMenuID`, `SetMenuID`, `GetMenuWidth`, `GetMenuHeight`, `SetMenuWidth`, `SetMenuHeight`, `GetMenuFont`, `SetMenuFont`, `GetMenuExcludesMarkColumn`, `SetMenuExcludesMarkColumn`, `SetMenuItemModifiers`, `GetMenuItemModifiers`, `SetMenuItemKeyGlyph`, `GetMenuItemKeyGlyph`, `SetMenuItemIndent`, `GetMenuItemIndent`, `SetMenuItemFontID`, `GetMenuItemFontID`, `SetMenuItemRefCon`, `GetMenuItemRefCon` (see [Trivial](#trivial)).

This phase is the guest-side model of [Menus](#menus) through [Menu size](#menu-size); it shows nothing on the host, and of the existing calls only `GetMenuEventTarget` changes.

- **Creation.**
  - `CreateNewMenu(id, attributes, &m)` makes an empty, untitled menu (`paramErr` for a NULL output).
  - `NewMenu(id, title)` makes one with a Pascal title and no attributes, or returns NULL.
  - `DuplicateMenu(src, &m)` makes "an entirely new menu that is an exact copy": ID, title and title icon (icons retained), attributes, enable bit, font, refcon, properties, help content and the items with all their fields (by-reference submenus retained, not duplicated, a decision), and the definition (an MDEF gets `kMenuInitMsg` "after the menu has been fully created"). Event handlers are not copied. The copy is not in the menu list.
- **Titles.** `SetMenuTitle`/`GetMenuTitle` (which fills the caller's `Str255` and returns it), `SetMenuTitleWithCFString`/`CopyMenuTitleAsCFString`. A new text title disposes of a title icon ("the Menu Manager will also dispose of the current title icon when a new text or icon title is supplied"). `SetMenuTitleIcon(m, type, icon)` accepts `kMenuNoIcon` (icon NULL, else `paramErr`), `kMenuIconSuiteType` (ownership taken), `kMenuIconRefType` and `kMenuCGImageRefType` (retained); other types are `paramErr`. `GetMenuTitleIcon` returns the type and the icon, not retained (either may be NULL).
- **Items.**
  - `AppendMenuItemTextWithCFString(m, s, attrs, cmd, &index)` and `InsertMenuItemTextWithCFString(m, s, after, attrs, cmd)` add an item with that text, attributes and command ID (`after` past the end, or `kHIMenuAppendItem`, appends); a NULL string is `paramErr`.
  - `AppendMenuItemText` and `InsertMenuItemText` add an enabled item with the Pascal text as it is.
  - `AppendMenu` and `InsertMenuItem` parse [metacharacters](#metacharacters).
  - `DeleteMenuItem(m, i)` removes an item (0 or past the end does nothing); `DeleteMenuItems(m, first, n)` removes `n` items from `first`, stopping at the end (`menuItemNotFoundErr` when `first` is 0 or past the end).
  - `CopyMenuItems(src, first, n, dst, after)` copies `n` items of `src` from `first` with all their fields into `dst` after item `after` (`paramErr` when `after` exceeds the destination's count: "you cannot specify an index value greater than the number of items"; `menuItemNotFoundErr` when the source range does not exist). `src` may be `dst`; the items are copied before any are inserted.
  - `CountMenuItems` counts them.
- **Fields.** Every accessor of the [item table](#items), [Keyboard equivalents](#keyboard-equivalents), [Submenus](#submenus), [Text and encodings](#text-and-encodings), [Enabling](#enabling), [Command IDs and searches](#command-ids-and-searches), [Properties and refcons](#properties-and-refcons) and [Multiple attributes at once](#multiple-attributes-at-once). `SetItemIcon(m, i, n)` sets the icon number (0 none) and removes a handle icon; `SetMenuItemIconHandle(m, i, type, h)` accepts types 0–9 (`paramErr` otherwise), removes the icon number, retains `IconRef`, `CGImageRef` and `kMenuIconResourceType` CFStrings (released when replaced or destroyed) and does not own the others ("disposing of the menu will not dispose of the icon handles"). `ChangeMenuItemAttributes(m, i, set, clear)` and `ChangeMenuAttributes(m, set, clear)` set before they clear. `HIMenuSetFont(m, i, font)` retains the font (NULL removes it); `HIMenuCopyFont` returns it retained, or NULL.
- **Size.** `CalcMenuSize`, `InvalidateMenuSize`, `IsMenuSizeInvalid` and the width and height accessors as in [Menu size](#menu-size).
- **Resources.** `GetMenu`, `GetNewMBar` and the `'xmnu'` resource as in [Resources](#resources).
- **The menu list**: `InsertMenu`, `DeleteMenu`, `ClearMenuBar`, `GetMenuHandle`, `GetMenuBar`, `SetMenuBar`, `DuplicateMenuBar`, `DisposeMenuBar`, `AcquireRootMenu`, `SetRootMenu`, and the [application menu](#the-application-menu), which exists from this phase on.
- **How this fits the existing code.** Nothing of today's menu code changes in this phase: `SetMenuBarFromNib` still builds `NSMenu`s directly until Phase 2. `GetMenuEventTarget` returns a menu's own target.

#### Metacharacters

`AppendMenu(m, data)` and `InsertMenuItem(m, data, after)` split `data` into items at each `;` and each Return (0x0D). In each item, these characters are not text (IM, Toolbox Essentials pp. 3-124 to 3-127, and the Carbon reference's Table A-1):

| Characters | Effect |
|---|---|
| `^` and the next character *c* | icon number *c* − `'0'` (a byte; `^2` is icon 2, resource ID 258) |
| `!` and the next character *c* | mark *c* |
| `<` and the run of `B`, `I`, `U`, `O`, `S` after it | style `bold` (1), `italic` (2), `underline` (4), `outline` (8), `shadow` (16) |
| `/` and the next character *c* | command key *c*; *c* = 0x1B gives the item a submenu by ID, the ID being the mark |
| `(` | disabled |

The rest, in order, is the text. Metacharacters may come before or after the text (`"(^2!=Everything<B/E"` is a disabled item with icon 2, mark `=`, bold, key `E` and the text `Everything`). A metacharacter at the end of an item with no character after it is ignored. An empty item is still added (IM: data "should not be an empty string"). Items without metacharacters get the defaults. `AppendMenu` adds the items in order at the end ("appends the menu items in the order in which they are listed"); `InsertMenuItem` inserts each, in order, after `after`, which gives "the reverse of their order" (`InsertMenuItem(m, "Paste/V;Copy/C;Cut/X;-;Undo/Z", 0)` gives the same menu as `AppendMenu(m, "Undo/Z;-;Cut/X;Copy/C;Paste/V")`); `after` past the end appends. Metacharacters are parsed as bytes of the Pascal string, before the text is converted to a CFString.

#### Resources

The Resource Manager gives `'MENU'`, `'MBAR'` and `'xmnu'` handles in native byte order ([`carbon-ui.md`, "Resources"](carbon-ui.md#resources)).

- **`GetMenu(id)`** reads `'MENU'` `id` (IM p. 3-151): menu ID, width and height placeholders, MDEF procID, filler, enable flags (bit 0 the menu, bits 1–31 items 1–31, later items enabled: "The Menu Manager automatically enables menu items greater than 31 when a menu is created"), the Pascal title, then per item a Pascal text, icon number, keyboard-equivalent byte, mark and style, up to a 0 length byte. The keyboard-equivalent byte is applied as `SetItemCmd` would (0x1B: submenu by ID, the mark byte being the ID; 0x1C: the icon byte is the text encoding; 0x1D, 0x1E: special values). Item texts are not parsed for metacharacters. The procID 0 (`textMenuProc`) and 63 (`kMenuStdMenuProc`) name the standard definition; another procID uses the definition registered for it with `RegisterMenuDefinition` (Phase 5) and otherwise `GetMenu` returns NULL ("If GetMenu is unable to read the menu or menu definition function … GetMenu returns NULL"). Then an `'xmnu'` of the same ID is applied ("GetMenu searches for an extended menu resource"). Every call makes a new menu ("In Carbon, the GetMenu function always returns a newly created MenuRef"). A missing `'MENU'` returns NULL with `ResError` as the Resource Manager left it. `'mctb'` resources are ignored.
- **`'xmnu'`** (Menus.r): a version (0 or 1), a count, then one entry per item from item 1: a key of 0 skips the item; a key of 1 has data:
  - version 0: command ID (4), modifiers (1), filler (1), filler (4), text encoding (4), refcon (4), refcon2 (4, ignored), submenu ID (2), font ID (2), key glyph (2);
  - version 1: command ID (4), modifiers (1), virtual key code (1), `MenuItemAttributes` (4), text encoding (4), refcon (4), indent (4), submenu ID (2), font ID (2), key glyph (2).

  An encoding of -1 (`sysScript`) or -2 (`currScript`, "use currScript for default") means the application text encoding. A non-zero submenu ID gives the item a submenu by ID; a non-zero glyph sets the glyph. Version 1 attributes are added to the item's attributes; the virtual key code is stored and used when the attributes include `kMenuItemAttrUseVirtualKey`. Other versions are ignored, a decision.
- **`GetNewMBar(id)`** reads `'MBAR'` `id` (a count, then `'MENU'` resource IDs), makes each menu with `GetMenu`, and returns a [menu bar handle](#the-menu-list-and-the-root-menu) holding them in order (the handle holds the references `GetMenu` returned). A missing `'MBAR'`, or a menu that cannot be made, returns NULL and releases the menus already made. The current menu list is not changed.

### Phase 2: the menu bar on the host, selection, command keys and commands

**Behaviour** (16): `PopUpMenuSelect`, `MenuChoice`, `LMGetTheMenu`, `MenuKey`, `MenuEvent`, `IsMenuKeyEvent`, `CancelMenuTracking`, `GetMenuTrackingData`, `GetMenuType`, `HIMenuSetSelection`, `InvalidateMenuEnabling`, `InvalidateMenuItems`, `IsMenuItemInvalid`, `UpdateInvalidMenuItems`, `GetMBarHeight`, `IsMenuBarInvalid`.
**Trivial** (2): `FlashMenuBar`, `SetMenuFlashCount`.

This phase implements [Drawing and invalidation](#drawing-and-invalidation), [Menu events](#menu-events), [Tracking sessions](#tracking-sessions), [Command keys](#command-keys), [Enabling events](#enabling-events), [Commands](#commands) and [Host mapping](#host-mapping), and the [amendments](#proposed-amendments-to-the-shared-model).

- **Selection.** `PopUpMenuSelect(m, top, left, item)` runs a pop-up session; `m` need not be in the menu list ("CarbonLib 1.1 and later, and Mac OS X, do not have this requirement"). `MenuChoice` returns what step 4 recorded (0 before any session). `LMGetTheMenu` returns the hilited menu's ID as above.
- **Command keys.** `MenuKey`, `MenuEvent` and `IsMenuKeyEvent` as in [Command keys](#command-keys); the dispatcher's matching is part of this phase.
- **Enabling and invalidation.** `InvalidateMenuEnabling`, `InvalidateMenuItems`, `IsMenuItemInvalid`, `UpdateInvalidMenuItems`, `IsMenuBarInvalid`; idle enabling.
- **Tracking data.** `CancelMenuTracking`, `GetMenuTrackingData`, `GetMenuType`, `HIMenuSetSelection`.
- **`GetMBarHeight`** as in [Host mapping](#host-mapping).
- **How this fits the existing code.**
  - **`MenuSelect(startPt)`** returns a pending host choice when there is one, and otherwise runs a menu-bar session from `startPt` (Correction 1). It no longer returns 0 unconditionally.
  - **`HiliteMenu(id)`** hilites the title of `id` when it is a top-level menu, making it `LMGetTheMenu`; 0, or an ID that is not a top-level menu, removes the hilite and makes `LMGetTheMenu` 0 ("If the menu ID is 0 or the specified menu ID isn't in the current menu list, HiliteMenu unhighlights whichever menu title is currently highlighted"). The hilite is model state; AppKit shows its own while tracking, a decision.
  - **`DrawMenuBar`** and **`InvalMenuBar`** act on the invalid flag and the mirror.
  - **`ShowMenuBar`**, **`HideMenuBar`** and **`IsMenuBarVisible`** keep the model's visibility headless too and send the visibility events (Corrections 2 and 3).
  - **Nib menus.** `SetMenuBarFromNib`, `CreateMenuBarFromNib` and `CreateMenuFromNib` ([`carbon-windows.md`, Phase 4](carbon-windows.md#phase-4-hiobject-archiving-custom-definitions-resources-and-nibs)) decode the archive into `MenuRef`s (Correction 4): an `IBCarbonMenu` becomes `CreateNewMenu` with its menu ID and attributes and its `title`; each item of its `items` becomes an item with its `title`, `keyEquivalent` (the command key, as stored), `keyEquivalentModifier` (an AppKit modifier mask mapped to Menu Manager modifiers: no Command flag gives `kMenuNoCommandModifier`, Shift, Option and Control give theirs; absent means Command alone), `command`, `separator` (`kMenuItemAttrSeparator`) and `submenu` (`SetMenuItemHierarchicalMenu` of the decoded child menu). The archive's other keys for menus and items (menu ID, disabled, checked, hidden, dynamic, not previous alternate, section header, submenu parent choosable, auto repeat, custom draw, include in command-key matching, auto disable, update single item, ignore meta, indent, help text) map to the fields and attributes of the same names, with their key names as the apps' archives use them; unknown keys are ignored. Each decoded menu gets `kEventHIObjectCreatedFromArchive`. `CreateMenuBarFromNib` returns a menu bar handle of the archive's top-level menus; `SetMenuBarFromNib` is `CreateMenuBarFromNib`, `SetMenuBar`, `DisposeMenuBar` and `DrawMenuBar` ("SetMenuBarFromNib automatically sets the menu bar you specified to be visible"). The first menu of a nib menu bar is the guest part of the application menu. `build_menu`, `add_standard_application_items` and the menu use of `S32CommandTarget` go away; `S32CommandTarget` stays for nib controls until the controls specification replaces them.
  - **Keeping the games and iMovie working.** Menu commands still reach guest handlers through the queue as `kEventCommandProcess` with the same command IDs, now dispatched to the menu first and carrying the `MenuRef` and index; Hide, Hide Others, Show All and Quit are application-menu items with today's command IDs and keys; nib key equivalents and modifiers keep their meaning; menus without handlers behave as today. iMovie HD's menus are Cocoa `NSMenu`s, which keep today's AppKit behaviour and today's `menu:` path; the regression sweep (`tools/regression.py`) and the iMovie acceptance runs check both.
  - `GetMenuEventTarget(m)`'s target now has the user focus target as its parent (amendment 1).

### Phase 3: the Help Manager

**Behaviour** (22): `HMGetHelpMenu`, `HMSetControlHelpContent`, `HMGetControlHelpContent`, `HMSetWindowHelpContent`, `HMGetWindowHelpContent`, `HMSetMenuItemHelpContent`, `HMGetMenuItemHelpContent`, `HMInstallControlContentCallback`, `HMInstallWindowContentCallback`, `HMInstallMenuTitleContentCallback`, `HMInstallMenuItemContentCallback`, `HMGetControlContentCallback`, `HMGetWindowContentCallback`, `HMGetMenuTitleContentCallback`, `HMGetMenuItemContentCallback`, `HMAreHelpTagsDisplayed`, `HMSetHelpTagsDisplayed`, `HMSetTagDelay`, `HMGetTagDelay`, `HMDisplayTag`, `HMHideTag`, `HMHideTagWithOptions`.
**Documented failure** (2): `HMSetMenuHelpFromBalloonRsrc`, `HMSetDialogHelpFromBalloonRsrc`.
**Trivial** (12): `NewHMControlContentUPP`, `NewHMWindowContentUPP`, `NewHMMenuTitleContentUPP`, `NewHMMenuItemContentUPP`, `DisposeHMControlContentUPP`, `DisposeHMWindowContentUPP`, `DisposeHMMenuTitleContentUPP`, `DisposeHMMenuItemContentUPP`, `InvokeHMControlContentUPP`, `InvokeHMWindowContentUPP`, `InvokeHMMenuTitleContentUPP`, `InvokeHMMenuItemContentUPP`.

As in [Help tags](#help-tags).

- **Errors.** An invalid window is `errInvalidWindowRef`, an invalid control `errUnknownControl`, an invalid menu `menuInvalidErr`, a bad item `menuItemNotFoundErr`; NULL outputs are `paramErr`.
- **Controls.** The control calls store their data on the view; the controls specification gives the view hierarchy that automatic tags walk, and its nib decoder attaches nib help text with `HMSetControlHelpContent`.
- **How this fits the existing code.** Nothing exists today.

### Phase 4: resource-name menus, font menus and contextual menus

**Behaviour** (10): `AppendResMenu`, `InsertResMenu`, `InsertFontResMenu`, `InsertIntlResMenu`, `CreateStandardFontMenu`, `UpdateStandardFontMenu`, `GetFontFamilyFromMenuSelection`, `ContextualMenuSelect`, `IsShowContextualMenuClick`, `IsShowContextualMenuEvent`.
**Documented failure** (3): `CMPluginExamineContext`, `CMPluginHandleSelection`, `CMPluginPostMenuCleanup`.
**Trivial** (2): `InitContextualMenus`, `ProcessIsContextualMenuClient`.

- **Resource names.** `AppendResMenu(m, type)` "searches all resource files open to your application" (the resource chain, [`carbon-core.md`](carbon-core.md)) for resources of `type` and appends their names "in alphabetical order" (`CFStringCompare` with `kCFCompareCaseInsensitive` of the names, ties broken by byte order, a decision), each name once, leaving out unnamed resources and names beginning with `.` or `%`. Each item gets the defaults. `InsertResMenu(m, type, after)` inserts the same list after `after`, in alphabetical order. Both leave `SetResLoad(true)` ("calls … SetResLoad (specifying TRUE …) before returning"). For `'FONT'` and `'FOND'` they list the font families instead (see below): host fonts are not resources ("Font-related resource types … " stay in font files, [`text-drawing.md`](text-drawing.md)). For `'DRVR'` they add nothing: there are no desk accessories ("Carbon does not support desk accessories").
- **Font menus** use [`text-drawing.md`](text-drawing.md)'s font families (the visible families of `FMCreateFontFamilyIterator`, named by `FMGetFontFamilyName`).
  - `CreateStandardFontMenu(m, after, firstID, options, &count)` inserts one item per family after `after`, sorted as above, with the family's name (the host family name, as a CFString). Items made by the font-menu calls remember their family and face. With `kHierarchicalFontMenuOption`, each family with more than one face gets a submenu (menu IDs `firstID`, `firstID` + 1, …, inserted into the hierarchical portion) with one item per face, in instance order, named by the face's style name; `count` (may be NULL) is the number of submenus, else 0.
  - `UpdateStandardFontMenu(m, &count)` rebuilds the items and submenus that `CreateStandardFontMenu` made in `m` when the font generation (`FMGetGeneration`) changed since, and otherwise changes nothing ("returns immediately without modifying the font menu if no changes occurred").
  - `InsertFontResMenu(m, after, scriptFilter)` inserts the family names as `InsertResMenu(m, 'FOND', after)` does when `scriptFilter` is `smRoman` (0) or `smAllScripts` (-3), and nothing for other scripts, since every family is Mac Roman here (`FMGetFontFamilyTextEncoding`). `InsertIntlResMenu(m, type, after, scriptFilter)` is `InsertFontResMenu` for `'FONT'` and `'FOND'` and `InsertResMenu` otherwise.
  - `GetFontFamilyFromMenuSelection(m, item, &family, &style)`: for an item made by a font-menu call, its family and style (a face's QuickDraw style for a face item, 0 for a family item); for any other item, the family `FMGetFontFamilyFromName` gives for the item's text in Mac Roman, and style 0 (normal). A text that names no family is `kFMInvalidFontFamilyErr` (-981), a decision. NULL outputs are `paramErr`.
- **Contextual menus.**
  - `IsShowContextualMenuClick(&event)` is true for a `mouseDown` record with `controlKey` in its modifiers (a right-click "does not return true with IsShowContextualMenuClick unless the mouse manufacturer's driver software deliberately returns Control-left-click").
  - `IsShowContextualMenuEvent(e)` needs `kEventParamMouseButton` and `kEventParamKeyModifiers` ("it only requires that the event contain kEventParamMouseButton and kEventParamKeyModifiers parameters") and is true for the secondary button, or the primary button with `controlKey` ("properly supports right-click activation"); false otherwise.
  - `ContextualMenuSelect(m, pt, reserved, helpType, helpString, selection, &type, &id, &item)` runs a contextual session as `PopUpMenuSelect(m, pt.v, pt.h, 1)` does. No plug-in items are added: there are no contextual menu plug-ins, a decision. With `kCMHelpItemOtherHelp` a separator and an item with `helpString` are appended for the session and removed afterwards ("it will remove those items before returning, leaving the menu in its original state"); choosing it gives `kCMShowHelpSelected` and `noErr`, and sends no command (it is a system item). The other help types add nothing (there is no Apple Guide on Mac OS X, a decision). An application item chosen and not handled gives `kCMMenuItemSelected`, the menu ID and item, `noErr`. Nothing chosen, or a command a handler handled, gives `kCMNothingSelected` and `userCanceledErr` (-128) ("Returns userCanceledErr and sets outUserSelectionType to kCMNothingSelected if the user selects an item that requires no additional actions on your part"). A NULL menu tracks only the help item when there is one, and otherwise returns `userCanceledErr` at once. In window sessions the menu is shown with AppKit.
- **How this fits the existing code.** Nothing exists today.

### Phase 5: custom menu definitions and menu views

**Behaviour** (13): `CreateCustomMenu`, `RegisterMenuDefinition`, `SetMenuDefinition`, `GetMenuDefinition`, `EraseMenuBackground`, `ScrollMenuImage`, `HIMenuGetContentView`, `HIMenuViewGetMenu`, `HIMenuSetItemViewClass`, `HIMenuCopyItemViewClass`, `HIMenuGetItemView`, `HIMenuItemViewGetEnclosingMenuItem`, `HIMenuItemViewCancelMenuTracking`.
**Trivial** (3): `NewMenuDefUPP`, `DisposeMenuDefUPP`, `InvokeMenuDefUPP`.

- **Definitions.** `CreateCustomMenu(&spec, id, attributes, &m)` with `kMenuDefProcPtr` (a `MenuDefUPP`) or `kMenuDefClassID` (an HIObject class ID and an initialization event, both copied); another type is `paramErr`. `SetMenuDefinition(m, &spec)` replaces the definition (the old MDEF gets `kMenuDisposeMsg`, the new one `kMenuInitMsg`). `GetMenuDefinition(m, &spec)` returns it, or `menuUsesSystemDefErr` (-5621) for the standard one ("If you call GetMenuDefinition on a menu that uses the standard system MDEF or menu content HIView, the function returns menuUsesSystemDefErr"). `RegisterMenuDefinition(procID, &spec)` binds a `'MENU'` procID for `GetMenu`; NULL unregisters ([`carbon-ui.md`, "Definition procedures"](carbon-ui.md#resources)).
- **MDEF messages** (Menus.h, "A Short Course on Menu Definition Functions"; the Carbon messages only). The definition is called as `void proc(short message, MenuRef m, Rect *menuRect, Point hitPt, short *whichItem)`:
  - `kMenuInitMsg` (8) at creation, with `whichItem` pointing at an `OSErr` set to 0; a non-zero value destroys the menu (without `kMenuDisposeMsg`, a decision) and is returned by the creating call ("this will cause the Menu Manager to destroy the menu and return an error back from the API that was used to create the menu"), with the output NULL.
  - `kMenuDisposeMsg` (9) at destruction.
  - `kMenuSizeMsg` (2) from `CalcMenuSize`'s default handler, with `hitPt` the largest allowed size (h: the main display's width, v: its height minus the menu bar; `gestaltMenuMgrSendsMenuBoundsToDefProc` is reported set); the definition calls `SetMenuWidth`/`SetMenuHeight`, and the default handler reports those values and restores the old ones before `CalcMenuSize` stores the result ("The default handler for this event saves the old width and height before calling the MDEF and restores them afterwards").
  - `kMenuPopUpMsg` (3) before a pop-up opens, with `menuRect` the available bounds on entry, `hitPt` the requested top-left with the coordinates swapped (h holds v), and `whichItem` the requested item; the definition writes the menu's bounds into `menuRect` and the virtual top into `*whichItem`. The bounds replace the [model layout](#the-model-layout)'s frame.
  - `kMenuDrawMsg` (0) when a menu opens, after the opening events, with `whichItem` pointing at an `MDEFDrawData` (tracking data with the menu, and `context` a `CGContextRef` over the menu's image) and the current port the menu's image port; it may fill `virtualMenuTop`/`Bottom`.
  - `kMenuFindItemMsg` (10) for the pointer position at each tracking step, with an `MDEFFindItemData`; the definition fills `itemUnderMouse`, `itemSelected` and `itemRect`, which replace the model layout's item under the pointer.
  - `kMenuHiliteItemMsg` (11) with an `MDEFHiliteItemData` (previous and new item, context) when `itemSelected` changes.
  - `kMenuDrawItemsMsg` (12) with an `MDEFDrawItemsData` when items change while the menu is open (dynamic items, `UpdateInvalidMenuItems`).
  - `kMenuCalcItemMsg` (5) when `GetMenuTrackingData` needs an item's rectangle.
  - `kMenuThemeSavvyMsg` (7) is not sent: the Appearance Manager's colours are not used, a decision.

  In a session, an MDEF menu gets, after the events of [step 2](#tracking-sessions): `kMenuPopUpMsg` (pop-ups only), then `kMenuDrawMsg`; then, for the starting point and after each mouse event, `kMenuFindItemMsg`, followed by `kMenuHiliteItemMsg` when `itemSelected` changed. The chosen item is the last `itemSelected` at release, if it [can be chosen](#enabling). `EraseMenuBackground(m, rect, ctx)` clears `rect` (local coordinates of the current port, which is the menu's image port during messages) to transparent in `ctx`, or in a context over the current port when NULL; `ScrollMenuImage(m, rect, dh, dv, ctx)` moves the pixels inside `rect` by (dh, dv) in the same way, keeping alpha. Outside messages they work on the current port.
- **The menu's image.** A custom menu is drawn by 32Silicon into an image of its size: a 32-bit ARGB buffer with a port and a context over it, like a frameless window's structure buffer. Headless it is drawn and never shown.
- **HIView-based menus.** On Mac OS X 10.3 and later "all standard menus are implemented as HIViews". `HIMenuGetContentView(m, type, &view)` returns the content view for that menu type (one per `kThemeMenuTypePullDown`, `PopUp`, `Hierarchical`), made on first use with `HIObjectCreate` of the menu's class ID — `kHIStandardMenuViewClassID` (`com.apple.HIStandardMenuView`, kind `'smnu'`) for standard menus — and an initialization event (the definition's, or a new one) with `kEventParamMenuRef` added ("The kEventHIObjectInitialize event for HIMenuView and HIStandardMenuView is expected to contain … kEventParamMenuRef"); it has the view ID `kHIViewMenuContentID` and is released with the menu. MDEF menus give `noErr` and NULL ("If the menu uses an MDEF instead of an HIView to draw its content, noErr is returned but the output HIViewRef is set to NULL"). `HIMenuViewGetMenu(view)` returns the menu of an `HIMenuView` (`com.apple.HIMenuView`, kind `'menu'`) or subclass, the standard view included, else NULL. The two classes are registered by this family; the controls specification gives the view model. For an HIView-based menu, the content view's `kEventControlGetOptimalBounds` gives the size, `kEventControlDraw` draws the menu's image, and `kEventControlHitTest` at the pointer gives the item under it as the part code (a decision).
- **Item views.** `HIMenuSetItemViewClass(m, i, classID, initEvent)` records a class (NULL clears it; an item view already made stays) and `HIMenuCopyItemViewClass` returns copies (the caller releases them); `HIMenuGetItemView(m, i, type, &view)` makes the view on first use with `kEventParamMenuRef` and `kEventParamMenuItemIndex` in its initialization event, embeds it in the content view and sizes it from `kEventControlGetOptimalBounds`; NULL when the item has no class. On MDEF menus all three are `paramErr` ("paramErr will be returned if an MDEF-based menu is provided"). `HIMenuItemViewGetEnclosingMenuItem(view, &m, &i)` walks up from `view` to an item view and returns true with its menu and current index, false otherwise (also during construction and initialization). `HIMenuItemViewCancelMenuTracking(view, immediate, reason)` cancels the session of the view's menu (`paramErr` for a view not in a menu).
- **Custom-drawn items** (`kMenuItemAttrCustomDraw`) get `kEventMenuDrawItem` and `kEventMenuDrawItemContent` (sent to the menu) with a context over the menu's image when the menu is drawn.
- **What AppKit shows.** `NSMenu` draws only standard items, but an `NSMenuItem` can hold a view. A menu with a custom definition, an HIView content class, item views or custom-drawn items is mirrored with item views (`S32MenuItemView`) presenting 32Silicon's drawing: for MDEF and content-view menus, one item whose view shows the whole menu's image; for item views and custom-drawn items, a view per item showing that item's part of the image. Mouse movement over these views runs `kMenuFindItemMsg`/`kMenuHiliteItemMsg` (or the hit test) and redraws; a mouse-up chooses the selected item, which comes back as a host choice. The rest of a menu stays standard `NSMenuItem`s.
- **How this fits the existing code.** Nothing exists today.

## Documented failures

Each returns exactly what the table says and changes nothing else.

| Function | Phase | Result |
|---|---|---|
| `GetMCInfo()` | 1 | NULL: "Mac OS X does not support menu color tables; this API has no effect" ("If the copy fails, GetMCInfo returns NULL"). |
| `GetMCEntry(id, item)` | 1 | NULL ("GetMCEntry does nothing"; "If the specified entry is not found, GetMCEntry returns NULL"). |
| `SetMCInfo(table)`, `SetMCEntries(n, entries)`, `DeleteMCEntries(id, item)`, `DisposeMCInfo(table)` | 1 | Nothing; `DisposeMCInfo` does not dispose of the handle ("this API has no effect"). |
| `HMSetMenuHelpFromBalloonRsrc(m, id)`, `HMSetDialogHelpFromBalloonRsrc(d, id, start)` | 3 | `noErr`, and no help content is attached: "Though this API is exported from CarbonLib and Mac OS X, it is completely non-functional." `noErr` rather than an error, so programs that check the result keep going, a decision. |
| `CMPluginExamineContext(instance, context, pairs)` | 4 | `unimpErr` (-4); `pairs` unchanged. These are the entry points a contextual-menu plug-in implements, and 32Silicon loads no plug-ins. |
| `CMPluginHandleSelection(instance, context, command)` | 4 | `unimpErr` (-4). |
| `CMPluginPostMenuCleanup(instance)` | 4 | Nothing. |

That is 11 functions, all missing.

## Trivial

One line each. Phase in brackets. UPPs follow the rule of [`carbon-ui.md`](carbon-ui.md#how-the-family-specifications-use-this-model): `New…` returns the routine, `Dispose…` does nothing, `Invoke…` calls it. In C the 10.6 headers define these as macros for Mach-O; the exported functions still exist for programs that call them directly.

| Function | Behaviour |
|---|---|
| `GetMenuRetainCount(m)` [1] | The menu's retain count; 0 for an invalid menu. |
| `GetMenuID(m)`, `SetMenuID(m, id)` [1] | Read and write the menu ID ("you can use this function to change it later"); a top-level menu's change invalidates the menu bar. |
| `GetMenuWidth(m)`, `GetMenuHeight(m)`, `SetMenuWidth(m, w)`, `SetMenuHeight(m, h)` [1] | Read and write the stored size; -1 invalidates it ([Menu size](#menu-size)). |
| `GetMenuFont(m, &font, &size)`, `SetMenuFont(m, font, size)` [1] | Read and write the menu's QuickDraw font ID and size (0 means standard); `noErr`. |
| `GetMenuExcludesMarkColumn(m)`, `SetMenuExcludesMarkColumn(m, on)` [1] | Read and change `kMenuAttrExcludesMarkColumn`. |
| `SetMenuItemModifiers`, `GetMenuItemModifiers` [1] | Read and write the item's modifiers byte. |
| `SetMenuItemKeyGlyph`, `GetMenuItemKeyGlyph` [1] | Read and write the item's glyph (0 none). |
| `SetMenuItemIndent`, `GetMenuItemIndent` [1] | Read and write the indent level. |
| `SetMenuItemFontID`, `GetMenuItemFontID` [1] | Read and write the item's QuickDraw font ID ("overrides the font ID specified with the SetMenuFont API"). |
| `SetMenuItemRefCon`, `GetMenuItemRefCon` [1] | Read and write the item's refcon. |
| `FlashMenuBar(id)` [2] | Draws nothing: titles are hilited only in the model and the screen flash belongs to the host's accessibility settings. |
| `SetMenuFlashCount(count)` [2] | Stores the count; no effect ("In Mac OS X, the flash count is always 1"). |
| `NewHMControlContentUPP`, `NewHMWindowContentUPP`, `NewHMMenuTitleContentUPP`, `NewHMMenuItemContentUPP`, `DisposeHMControlContentUPP`, `DisposeHMWindowContentUPP`, `DisposeHMMenuTitleContentUPP`, `DisposeHMMenuItemContentUPP`, `InvokeHMControlContentUPP`, `InvokeHMWindowContentUPP`, `InvokeHMMenuTitleContentUPP`, `InvokeHMMenuItemContentUPP` [3] | UPP rule. |
| `InitContextualMenus()` [4] | `noErr` ("On Mac OS X, it is not necessary to call InitContextualMenus"). |
| `ProcessIsContextualMenuClient(&psn)` [4] | True: every Mac OS X process can show contextual menus, and the argument is ignored ("this API ignores the inPSN parameter"). |
| `NewMenuDefUPP`, `DisposeMenuDefUPP`, `InvokeMenuDefUPP` [5] | UPP rule. |

That is 40 functions: 29 missing and 11 host-exported.

## Bridge to host

None: every function of these headers works on emulated menus, windows or views.

## Counts

From the tier-2 list and the phase lists above; a script checked that every missing and host-exported function is in exactly one class and phase, that no bridged function is, and that this document names every one of them.

| Header | Missing | Host | Behaviour | Documented failure | Trivial | Bridge to host |
|---|---:|---:|---:|---:|---:|---:|
| `Menus.h` | 98 | 77 | 138 | 9 | 28 | 0 |
| `MacHelp.h` | 29 | 7 | 22 | 2 | 12 | 0 |
| `HIMenuView.h` | 1 | 0 | 1 | 0 | 0 | 0 |
| **Total** | **128** | **84** | **161** | **11** | **40** | **0** |

By phase:

| Phase | Behaviour | Documented failure | Trivial | Bridge to host | Total |
|---|---:|---:|---:|---:|---:|
| 1 Menus, items and the menu list | 100 | 6 | 21 | 0 | 127 |
| 2 The menu bar on the host, selection, command keys and commands | 16 | 0 | 2 | 0 | 18 |
| 3 The Help Manager | 22 | 2 | 12 | 0 | 36 |
| 4 Resource-name menus, font menus and contextual menus | 10 | 3 | 2 | 0 | 15 |
| 5 Custom menu definitions and menu views | 13 | 0 | 3 | 0 | 16 |
| | **161** | **11** | **40** | **0** | **212** |

Of the 161 behaviour functions, 88 are missing and 73 host-exported. Phase 2 also reworks the 7 bridged functions and the window family's 3 nib-menu functions.

## Corrections

Already provided functions whose current behaviour contradicts the documentation. Each has test lines that fail today, or a reproduction where a guest test cannot reach the behaviour.

1. **`MenuSelect` always returns 0.** It must track the menu bar and return "the menu ID of the menu, and … the item number of the menu item chosen by the user". Test: `carbon_menus_select`, "menu select open: result 00800001", "submenu choice: result 00820002".
2. **`IsMenuBarVisible` is always true headless**, even after `HideMenuBar` ("makes the menu bar invisible and unselectable"). Test: `carbon_menus_select`, "hidden: visible 0".
3. **`HideMenuBar` and `ShowMenuBar` send no events**, though "calling this function causes the kEventMenuBarHidden event to be sent to the application target". Test: `carbon_menus_select`, "bar events: hidden 1 shown 1".
4. **Nib menus have no `MenuRef`s.** `SetMenuBarFromNib` builds only `NSMenu`s, so `AcquireRootMenu`, `GetMenuHandle`, the command-ID calls and the enabling calls never see them, and their commands carry a NULL `MenuRef` ("the event will still contain a valid MenuRef and MenuItemIndex"). Test: `carbon_menus_nib`, every line after "set menu bar from nib 0". The NULL `MenuRef` in a chosen item's command is reproduced by hand: a nib program with a `kEventCommandProcess` handler that prints `menu.menuRef`, run with `S32_INPUT_SCRIPT=1:menu:File/Open`.
5. **Command keys never reach the guest.** `pump_one` gives Command key-downs to `performKeyEquivalent:` of the AppKit menu, so no `kEventMenuEnableItems`/`kEventCommandUpdateStatus` precedes matching and a key that matches is never seen by `WaitNextEvent` even when no handler handles its command ("the command key event will be returned from WaitNextEvent or ReceiveNextEvent as normal"). Window sessions only, so reproduced by hand: a nib program with a Command-O item, no command handler and a `WaitNextEvent` loop never receives Command-O. The headless model is tested by `carbon_menus_select`, "dispatcher: …".

## Proposed amendments to the shared model

These change [`carbon-ui.md`](carbon-ui.md) and [`carbon-windows.md`](carbon-windows.md) for menus. They are implemented with Phase 2.

1. **A menu's parent is the user focus target**, not the application. carbon-ui ("Event targets and handlers", Containment) says "A menu's parent is the application". CarbonEvents.h sends menu events "first to the menu … and then to the user focus target", and menu commands go "to the user focus window, as normal for menu-generated commands" (kHICommandSelectWindow), so an event a menu leaves unhandled continues at the user focus target (the focused view, its window, the application). A submenu's parent is the user focus target too, not its parent menu, a decision.
2. **"Sent to all handlers"** means `kEventTargetSendToAllHandlers` along the whole propagation path for the menu events listed in [Menu events](#menu-events), with `userCanceledErr` from any handler of `kEventMenuBeginTracking` or `kEventMenuOpening` cancelling. carbon-ui defines the option but not this use.
3. **Built-in application handlers.** The basic application handler also answers an unhandled `kHICommandPreferences` with a `kAEShowPreferences` Apple event (QA1079). The standard application handler of `RunApplicationEventLoop` answers a `kEventMouseDown` in the menu bar by calling `MenuSelect` and then `HiliteMenu(0)` (the standard handler "calls MenuSelect for you to begin tracking when the user clicks in a menu"), and `kHICommandAbout` with `HIAboutBox` ("RunApplicationEventLoop installs a handler for this command ID on the application target"). carbon-ui lists neither.
4. **The menu bar in `FindWindow`.** carbon-windows has `FindWindow` report `inMenuBar` for the top 22 points headless. It should report it only while the menu bar is visible ("invisible and unselectable"), over a height of `GetMBarHeight()`, so a full-screen program that hid the menu bar gets clicks there.
5. **Scripted input in the menu bar.** carbon-ui's headless input turns scripted mouse actions on Carbon windows into posted Carbon events; points in the menu bar should be posted the same way, and `menu:` and `command:` resolve through the Menu Manager as in [Host mapping](#host-mapping).
6. **Idle points.** carbon-ui renders compositing windows "when an event loop is about to wait". Idle enabling and the menu bar's update use the same point, extended to calls that find no event to return with a zero timeout, so programs polling `ReceiveNextEvent(kEventDurationNoWait)` still get menu enabling.
7. **Host mapping table.** The row "Menu bar and pop-up menus | `NSMenu` | AppKit" gains: "custom menu content and custom items: `NSMenuItem` views showing 32Silicon's drawing".

## Tests

Every test is a C program in `tests/guest/` (or an `app_NAME/` directory with `main.c` and `resources.txt`; shared helpers are in `carbon_menus_check.h`, including `mc_p` for Pascal strings, since clang has no `\p` escape) whose first line is `// sdk: 10.6`, so it compiles against the 10.6 SDK headers with their real declarations. The full expected output is `NAME.expected.pending`. Expected results come from the documentation (each file names its sources in its header comment), never from running anything; where the sources are silent, a decision of this document is named. Everything runs headless and muted in a few seconds and drives selection with posted mouse events over the [model layout](#the-model-layout) and with keyboard events and records. Values that depend on the host (menu widths, font families) are printed as relations.

"Today" is the number of expected lines that already appear in the output under `menu-spec` at `ae8f9e7` (`S32_MUTE=1 S32_HEADLESS=1`, arm64 interpreter). Every test builds without warnings and runs to completion in about a second, with no host fault: the missing calls fail soft, and the tests guard every CF call on a menu they could not make.

| Test | Phase | Sources | Checks | Today |
|---|---|---|---|---|
| `carbon_menus_model.c` | 1 | Menus.h; Menu Manager Reference and its deprecation appendix; Inside Macintosh: Macintosh Toolbox Essentials ch. 3; QA1079; Carbon Porting Guide | Creation, IDs, titles, CFString items, attributes, enabling (menu bit, items past 31, all items, icons), marks and `CheckMenuItem`, styles, command keys, virtual keys and glyphs, modifiers, indent, refcon, font IDs, command IDs and searches through submenus, command marks and properties, item properties and their errors, `CopyMenuItemData`/`SetMenuItemData`, submenus by reference and parents, `DuplicateMenu`, `CopyMenuItems`, `DeleteMenuItems`, size validity, retain counts, the application menu | 0 of 53 |
| `carbon_menus_classic.c` | 1 | Inside Macintosh ch. 3 (AppendMenu, InsertMenuItem, the menu list, GetMenuBar, SetMenuBar); Menu Manager Reference; Menus.h | Metacharacter parsing (the documented examples), `InsertMenuItem`'s reverse order, the text-only calls, Pascal texts and titles, `SetItemCmd` and submenus by ID, icons and the 0x1C encoding, the menu list (`InsertMenu` order and before-ID, the hierarchical portion, `GetMenuHandle`, `DeleteMenu`, `ClearMenuBar`), menu bar handles and their layout, `SetMenuBar`/`DuplicateMenuBar`/`DisposeMenuBar` and retain counts, the root menu, the menu bar's invalid flag | 0 of 32 |
| `app_carbon_menus_resources/` | 1 | Inside Macintosh pp. 3-151 to 3-155; Menus.r; Menu Manager Reference (GetMenu, GetNewMBar) | `'MENU'` items, enable flags, keys, marks, styles, icons, submenu IDs and encodings; `'xmnu'` versions 0 and 1; `GetMenu` making a new menu each call and failing for a missing resource and an unregistered procID; `GetNewMBar` and `SetMenuBar` | 0 of 15 |
| `carbon_menus_select.c` | 2 | CarbonEvents.h menu and command events; Menu Manager Reference (MenuSelect, PopUpMenuSelect, MenuKey, MenuEvent, IsMenuKeyEvent, CancelMenuTracking, HideMenuBar); Inside Macintosh ch. 3; Carbon Event Manager Programming Guide | Session event order and targets, results, hilite and `LMGetTheMenu`, `MenuChoice`, disabled and outside releases, submenus, handled commands, `CancelMenuTracking`, tracking data, pop-ups, `MenuKey` (case, order, disabled items, submenus, reserved characters), `MenuEvent` with modifiers, `IsMenuKeyEvent` options, `kEventMenuMatchKey`, enabling before matching, `kMenuItemAttrAutoDisable`, `kMenuItemAttrUpdateSingleItem`, idle enabling, item invalidation, the dispatcher's command keys with and without a handler, menu bar visibility and its events | 2 of 34 ("unhilited 0" and "outside: …", which today's 0 from `MenuSelect` and the failing `LMGetTheMenu` and `MenuChoice` give by accident) |
| `carbon_menus_nib.c` | 2 | Carbon Menus guide (Creating Menus From a Nib file); IBCarbonRuntime.h; Menus.h | A nib bundle written under `TMPDIR` at run time (app bundles in `tests/guest` carry only `resources.txt`) and decoded into `MenuRef`s: the root menu, titles, items, keys, modifiers, commands, separators, submenus, the application menu, `CreateMenuFromNib` | 2 of 12 (the nib opens and `SetMenuBarFromNib` succeeds) |
| `carbon_help_tags.c` | 3 | MacHelp.h; Carbon Help Manager Reference; Providing Help Tags in Carbon | Defaults, the delay, content round trips and retain counts, content type errors, menu item and title content, callbacks, `HMDisplayTag` and `HMHideTag`, the balloon calls, the Help menu and `InsertMenu` before it, an automatic window tag through a callback (supply and dispose) | 0 of 12 |
| `carbon_menus_context.c` | 4 | Menus.h (contextual menus); Menu Manager Reference; text-drawing.md | `IsShowContextualMenuClick`, `IsShowContextualMenuEvent`, `ContextualMenuSelect` results and the help item, the plug-in calls, `CreateStandardFontMenu` against the family iterator, `GetFontFamilyFromMenuSelection` | 0 of 12 |
| `app_carbon_menus_resmenu/` | 4 | Inside Macintosh pp. 3-128, 3-129; Menu Manager Reference deprecation appendix | `AppendResMenu` and `InsertResMenu` order and exclusions, font names for `'FOND'`, nothing for `'DRVR'` | 1 of 5 ("desk accessories: 0 items", by accident) |
| `app_carbon_menus_mdef/` | 5 | Menus.h (MDEF messages); Menu Manager Reference (CreateCustomMenu, RegisterMenuDefinition, GetMenuDefinition, MenuDefProcPtr); HIMenuView.h | `kMenuInitMsg` and a failing init, `GetMenuDefinition`, `kMenuSizeMsg`, a pop-up driven by `kMenuPopUpMsg`, `kMenuDrawMsg`, `kMenuFindItemMsg` and `kMenuHiliteItemMsg`, `kMenuDisposeMsg`, `RegisterMenuDefinition` with `GetMenu`, content views of standard, MDEF and HIView-based menus, `HIMenuViewGetMenu`, item views on MDEF menus | 2 of 14 ("unregistered: …" and "not a menu view: …", by accident) |

Calls not exercised by a test: the host mirror and host tracking (window sessions), the classic replay, `menu:` and `command:`, help tags shown on screen, menu help tags, `UpdateStandardFontMenu`, `InsertIntlResMenu`, item views and custom-drawn items, `EraseMenuBackground` and `ScrollMenuImage`, `HIMenuSetSelection`, the Help book command. Their behaviour is specified above and is checked by the harness sweep and by hand in window sessions.

## Sources

- SDK headers, `MacOSX10.6.sdk`, `Carbon.framework/Frameworks/HIToolbox.framework/Headers`: `Menus.h` (including "A Short Course on Menu Definition Functions" and the dynamic item notes), `MacHelp.h`, `HIMenuView.h`, `CarbonEvents.h` (menu and command events, menu context flags, `HICommand`, the command IDs), `IBCarbonRuntime.h`, `MacWindows.h`, and the Rez templates `Menus.r` and `MacHelp.r`. Latin-1 text. Structure layouts and constant values were measured with clang for `-target i386-apple-macos10.6` (`MenuBarHeader`, `HMenuBarHeader`, `MenuBarMenu` and `HMenuBarMenu` 6 bytes each, `MenuItemDataRec` 88, `MenuTrackingData` 24, `HMHelpContentRec` 534, `HICommand` 14).
- Apple, *Inside Macintosh: Macintosh Toolbox Essentials* (1993), chapter 3, "Menu Manager": "Adding Items to a Menu" (pp. 3-64 to 3-67, the metacharacter table and Listing 3-13), "Adding Fonts to a Menu" (3-69), and the reference, pp. 3-95 to 3-157 (the menu record, the menu list, InitMenus, NewMenu, GetMenu, InsertMenu, DeleteMenu, ClearMenuBar, GetNewMBar, GetMenuBar, SetMenuBar, GetMBarHeight, DrawMenuBar, InvalMenuBar, MenuSelect, MenuKey, MenuChoice, HiliteMenu, PopUpMenuSelect, GetMenuHandle, AppendMenu, InsertMenuItem, DeleteMenuItem, AppendResMenu, InsertResMenu, EnableItem, DisableItem, the item accessors, CheckItem, GetItemIcon, SetItemIcon, GetItemCmd, SetItemCmd, DisposeMenu, CountMItems, FlashMenuBar, SetMenuFlash, CalcMenuSize, the color table calls, MyMenuDef, the 'MENU', 'MBAR' and 'mctb' resources). https://developer.apple.com/library/archive/documentation/mac/pdf/MacintoshToolboxEssentials.pdf, read as extracted text.
- Apple, Menu Manager Reference (Carbon), archived 2009-08-16: https://web.archive.org/web/20090816170638/http://developer.apple.com/documentation/Carbon/Reference/Menu_Manager/Reference/reference.html, including the result codes; and its deprecation appendix, archived 2009-05-08: https://web.archive.org/web/20090508123434/http://developer.apple.com/documentation/Carbon/Reference/Menu_Manager/DeprecationAppendix/AppendixADeprecatedAPI.html.
- Apple, Carbon Specification, Menu Manager and Carbon Help Manager: https://web.archive.org/web/2009/http://developer.apple.com/documentation/Carbon/Reference/Carbon_Spec_Porting/Menu_Manager.html and …/Carbon_Help_Manager.html.
- Apple, Carbon Menus (Carbon Menu Manager guide): "Carbon Menus Concepts", https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/carbonmenus/carbonmenus_conc/carbonmenus_conc.html, and "Carbon Menu Tasks", https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/carbonmenus/carbonmenus_tasks/carbonmenus_tasks.html (the application menu's added items, the Preferences item, dynamic items, nib menus, command handling).
- Apple, Technical Q&A QA1079, "Enabling the application menu's "Preferences..." menu item on Mac OS X": https://developer.apple.com/library/archive/qa/qa2001/qa1079.html.
- Apple, Carbon Help Manager Reference, archived 2008-07-09: https://web.archive.org/web/20080709091803/http://developer.apple.com/documentation/Carbon/Reference/carbon_help_mgr/Reference/reference.html.
- Apple, Providing Help Tags in Carbon: "Carbon Help Manager Concepts", https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/ProvidingHelpTags/carbon_help_concepts/carbon_help_concepts.html, and "Carbon Help Manager Tasks for Adding Help Tags", https://developer.apple.com/library/archive/documentation/Carbon/Conceptual/ProvidingHelpTags/carbon_help_tasks/carbon_help_tasks.html.
- Apple, Carbon Event Manager Programming Guide, "Carbon Event Manager Concepts" (containment, UpdateStatus at window and application level, WaitNextEvent and the standard handlers for menu events), and the Carbon Porting Guide (the Quit item, `DisableMenuCommand(NULL, 'quit')`, the classic `MenuSelect`/`MenuKey` loop of the porting example, command IDs): see [`carbon-ui.md`, Sources](carbon-ui.md#sources).
- This repository's tree at `ae8f9e7`: `src/bridge/carbon_windows.m` (nibs, `build_menu`, `add_standard_application_items`, the bridged menu calls, `FindWindow`), `carbon_events.m` (command posting, `pump_one`), `carbon_ui.h`, `input_script.m`, the README's `S32_INPUT_SCRIPT` actions, and `docs/specs/carbon-ui.md`, `carbon-windows.md`, `carbon-core.md`, `quickdraw.md`, `text-drawing.md`.

Nothing Apple ships was disassembled, and no other implementation of these APIs was consulted.

## Decisions

Choices made where the sources are silent. Add to this list when you make one.

- **Menus are HIObjects** of class `com.apple.HIMenu`, abstract for `HIObjectCreate`.
- **Separators** are recognised from `kMenuItemAttrSeparator` or a leading hyphen without `kMenuItemAttrIgnoreMeta`; parsing never sets the attribute.
- **Dynamic groups** show the first member whose modifiers match, else the first member.
- **Metacharacters**: `^` takes one character, minus `'0'`; `<` takes the run of style letters after it; a trailing metacharacter is ignored.
- **The glyph table** for `SetMenuItemCommandKey`'s metavalues, and the inverse table for matching items by glyph.
- **Submenus by reference** are shared, not duplicated, by `DuplicateMenu` and `CopyMenuItems`.
- **Command-ID searches** are depth first, each menu once, the hierarchical portion and the application menu after the root; only the two counting and indexing calls send `kEventMenuPopulate`.
- **Properties**: no creator is reserved; short buffers get a partial copy and `noErr`.
- **The application menu** has menu ID 0, seven items, Preferences disabled and shown; it is not an item of the root menu. The first menu is its guest part when it is an Apple menu or comes from a nib.
- **Root items** made by `InsertMenu` have empty text and show their menu's title.
- **Fonts**: a menu without its own `HIMenuSetFont` font takes the one of the menu it was last attached to, and so on upwards, as on Mac OS X 10.7.5; `HIMenuCopyFont` still answers none. An item's font makes its row higher (ascent + descent + 2) but never lower than the menu's rows, and `SetMenuItemFontID` is used at the menu's size. Item styles and fonts are drawn in the visible menus.
- **The standard size**: 19 points per shown item; the width from the host menu font plus fixed allowances.
- **The model layout**: 100-point title slots, frames below titles and beside parent items, no screen fitting. It is used headless and for `MenuSelect` without a pending host choice in window sessions.
- **Session order**: Begin; per opening Populate (first), Opening, EnableItems and UpdateStatus (first); TargetItem before opening a title's menu; Closed deepest first; EndTracking to the root then the other opened menus; then the command. Sessions do not nest.
- **Context flags** for hierarchical-portion and application menus searched from NULL: `MenuBar` and `PullDown`.
- **`CancelMenuTracking`** without a matching session returns `noErr`.
- **The hilite** is model state; `HiliteMenu` of a non-top-level menu removes it.
- **The dispatcher** matches command keys only for keys with Command, or when an item without the Command modifier exists; it unhilites after the command.
- **Idle enabling** runs when an event loop finds no event to return, also with a zero timeout; inserted menus need enabling.
- **App-modal states** leave only the application menu choosable.
- **The classic replay**: unhandled host choices outside the application menu are replayed as a mouse-down at the title slot's centre and returned by the next `MenuSelect`.
- **`command:`** delivers the first item with the command whatever its state.
- **Help**: a missing content reads back as `kHMNoContent`; `HMDisplayTag` ignores `HMSetHelpTagsDisplayed`; the balloon calls return `noErr`; the Help menu has a help-book item only with `CFBundleHelpBookName`.
- **Resource-name menus** sort case-insensitively, list each name once, list font families for `'FONT'` and `'FOND'` and nothing for `'DRVR'`.
- **`GetFontFamilyFromMenuSelection`** returns `kFMInvalidFontFamilyErr` for a text that names no family.
- **Contextual menus** add no plug-in items, and a help item only for `kCMHelpItemOtherHelp`; a handled command gives `userCanceledErr`.
- **The plug-in entry points** return `unimpErr`.
- **MDEFs** get no `kMenuThemeSavvyMsg`; `kMenuSizeMsg`'s limits are the main display's size less the menu bar.
- **HIView-based menus** answer the item under the pointer through `kEventControlHitTest`'s part code.
- **`'xmnu'`** versions other than 0 and 1 are ignored; version 1 attributes are added to the item's.

## Open questions and how they were decided

- **Is the application menu's Preferences item hidden or disabled?** The Carbon Menus guide (2004) says the system "adds a Preferences menu item … but this is hidden by default"; QA1079 (2001) says it must be enabled with `EnableMenuCommand`. Decided: shown and disabled, so programs written to QA1079 get a working item and the others show a disabled one. A recorded run on real 32-bit Mac OS X would settle it.
- **Are the application menu's items in the program's first menu?** The Carbon Menus guide says the system "adds additional menu items to the end of the Application menu", which could mean the first `MenuRef` gains items. Decided: they are in a separate menu, so `CountMenuItems` of the program's own Apple menu stays what the program made, which is what programs that count or rebuild that menu expect.
- **What sends a menu command in a classic loop?** The Menu Manager Reference says `MenuSelect` itself sends `kEventCommandProcess`, but AppKit tracks the real menu bar before the guest calls `MenuSelect`. Decided: the command is sent when the host choice is dispatched, and an unhandled one is replayed to `MenuSelect` without sending the events again.
- **Event order at the end of a session** (Closed, EndTracking, CommandProcess) is not documented. Decided: menus close, tracking ends, then the command runs, as it does after a host menu closes.
- **Which items get `kEventCommandUpdateStatus`?** "Each menu item in a menu". Decided: every item except separators.
- **Cocoa programs and the Menu Manager.** On 32-bit Mac OS X, Cocoa's menus were backed by Carbon menus, so a Cocoa program could reach them through `AcquireRootMenu`. Decided: Cocoa guests' `NSMenu`s are AppKit's own and invisible to the Menu Manager; a guest that builds a Carbon menu bar gets the mirror as the main menu.
- **What `GetMBarHeight` returns while the menu bar is hidden.** Not documented. Decided: the bar's height, unchanged; `FindWindow` stops reporting `inMenuBar` instead.
- **Nib key names** beyond those today's loader reads are not documented. Decided: they are taken from the archives programs ship, and unknown keys are ignored.

## Decisions made while implementing

- **Phase 1.**
  - Menus are made with `hiobject_new` of the built-in `com.apple.HIMenu` class, which now carries an `abstract` flag so that `HIObjectCreate` of it returns `hiObjectClassIsAbstractErr`. Until Phase 2 a menu's target has the application target as its parent.
  - The root menu has menu ID 0 and no title; the application menu's title is the application name. Both are made the first time any Menu Manager call runs.
  - `IsMenuBarInvalid`, `InvalMenuBar`, `DrawMenuBar` (the flag only) and `GetMBarHeight` land here rather than in Phase 2, because `carbon_menus_classic`, a Phase 1 test, checks them. Phase 2 adds their host side.
  - Item 0 of `SetMenuItemRefCon`/`GetMenuItemRefCon` is the menu's refcon, as it is for the data calls.
  - `MenuHasEnabledItems` does not count separators, so a menu whose only enabled items are separators counts as having none (this matters for `kMenuAttrAutoDisable`).
  - Dynamic groups choose their shown member by Shift, Option and Control only. The Command key is not compared, because a menu is opened with the mouse and Command is not held then; with Command compared, only the first member could ever show.
  - The standard size adds the command-key and submenu allowances to each item before the widest is taken; an item with a glyph or a virtual key counts as having a command key.
  - `DuplicateMenu` does not copy a title icon that is an icon suite: the suite is owned by the menu and cannot be shared. Other title icons are retained.
  - `SetItemCmd(0x1B)` on an item whose mark is 0 records a submenu with ID 0. `SetMenuItemHierarchicalID` with 0 removes the submenu.
  - A non-zero `'xmnu'` submenu ID replaces any submenu the `'MENU'` keyboard-equivalent byte gave the item. A successful `GetMenu` leaves `ResError` at `noErr`, even when no `'xmnu'` exists.
  - In command-ID searches the root menu gets no `kEventMenuPopulate` (the context table gives it none), and submenus get their parent's context without `kMenuContextPullDown`.
  - `SetMenuItemHierarchicalMenu` with a non-NULL reference that is not a menu returns `menuInvalidErr`.
  - Properties go to and from `kMenuItemDataProperties` collections with the property creator as the collection tag and the property tag as the collection ID.
- **Phase 2.**
  - The seven amendments are implemented: menu targets' parent is the user focus target; the user focus target forwards `kEventTargetSendToAllHandlers` along the path, and a `userCanceledErr` from any handler of a send-to-all is its result; the application handler answers `kHICommandPreferences` with `kAEShowPreferences`, and, under the standard handler, `kHICommandAbout` with `HIAboutBox` and menu-bar mouse-downs with `MenuSelect` and `HiliteMenu(0)`; `FindWindow` reports `inMenuBar` only while the menu bar is visible; idle work runs where `ReceiveNextEvent`, the event loops and `WaitNextEvent` find no event, also with a zero timeout.
  - Only mouse-downs, mouse-ups and key events invalidate the enabling of the top-level menus when they are dispatched; mouse movement does not, so idle passes stay off the path of mouse-moved events. A change of the focus or active window is noticed at the next idle point by comparing with the previous one.
  - A command-key search sends `kEventMenuEnableItems` at most once to each menu it visits, however many of its items match the key.
  - The replayed mouse-down of a host choice carries the application target as `kEventParamPostTarget`, so a window under the menu bar never receives it, and is followed by a mouse-up; `MenuSelect` removes that mouse-up when it returns the pending choice, so the input state's button ends up released. Events that leave the queue before the replayed mouse-down do not drop the choice; any user input event after it does.
  - `PopUpMenuSelect` leaves `LMGetTheMenu` alone and sets `MenuChoice` like `MenuSelect`. `HiliteMenu` of a menu ID that is not a top-level menu, `MenuSelect` without a choice and the dispatcher after its command all clear the hilite.
  - Host tracking sessions begin on `NSMenuDidBeginTrackingNotification` and end on `NSMenuDidEndTrackingNotification` for the mirrored main menu; a menu AppKit asks to update outside tracking is refreshed without menu events. The dismissal reason is a selection when the last highlighted item can be chosen.
  - The mirror's application menu stands for two model menus: when there is a guest part it opens at level 0 and the application menu at level 1 (with the submenu context); otherwise the application menu opens at level 0. Application-menu items whose command the guest part already has (a nib's own Quit) are left out of the mirror, and so are separators that would follow another.
  - Mirrored submenus are new `NSMenu`s each time their parent is refreshed, because an `NSMenu` can have one supermenu while a `MenuRef` can be the submenu of several items. Dynamic groups are mirrored as AppKit alternates. Item and title icons are shown in the mirror: `kMenuCGImageRefType` images as they are, every other icon type and an item's resource icon number drawn by the icon renderer (amendment 5 of [`icons.md`](icons.md#amendments-to-other-specifications); sizes and resource rules in its Decisions made while implementing); `kMenuIconResourceType` is not shown. An item with a submenu is enabled in the mirror when it and its menu are enabled, so its submenu can be browsed.
  - The mirror is installed only in window sessions, and it stops being managed when something else (a Cocoa program) replaces the main menu, until the guest changes the menu bar through the Menu Manager again.
  - Nib menus: references (`<reference idRef>`) are resolved, as Plants vs. Zombies' archive needs for its application menu; the menu keys read are `menuID`, `title`, `disabled` and the `MenuAttributes` names in camel case (`excludesMarkColumn`, `autoDisable`, `usePencilGlyph`, `hidden`, `condenseSeparators`, `doNotCacheImage`, `doNotUseUserCommandKeys`), and the item keys `title`, `keyEquivalent`, `keyEquivalentModifier`, `command`, `submenu`, `checked`, `indent` and the `MenuItemAttributes` names in camel case (`disabled`, `iconDisabled`, `submenuParentChoosable`, `dynamic`, `notPreviousAlternate`, `hidden`, `separator`, `sectionHeader`, `ignoreMeta`, `autoRepeat`, `customDraw`, `includeInCmdKeyMatching`, `autoDisable`, `updateSingleItem`). The games' archives use `updateSingleItem`, `dynamic`, `disabled`, `autoDisable`, `notPreviousAlternate` and `separator`. `CreateMenuBarFromNib` releases the archive's menu-bar menu after taking its submenus.
  - `menu:` lists and resolves the application menu as one title, the application's name (or `Application`), holding the guest part's items and then the application menu's; the guest part is not listed again under its own title. The scripted session opens each menu on the path in order without a layout.
  - `menu:` and `menu:?` treat a dynamic group's other members as if their modifiers were held: a named alternate (Window/Minimize All in the games' nibs) can be chosen and is listed as enabled, as today's `NSMenu` listing showed it.
  - `CreateStandardWindowMenu` gives Minimize Command-M and Cycle Through Windows Command-`; the window items follow a separator, carry their window in the item refcon and check the active window, and are rebuilt by the menu's built-in handler at each `kEventMenuPopulate`. `kHICommandSelectWindow` from such an item selects its window.
  - The application's Dock tile menu gets `kEventMenuPopulate`, `kEventMenuOpening` and `kEventMenuEnableItems` (context 0) before AppKit shows it; a window's Dock tile menu is not shown.

- **Phase 3.**
  - The help content and callbacks of windows and views are kept in a table keyed by the object; destroying the HIObject drops its entry and releases its strings. Menu titles and items keep theirs in the menu.
  - Automatic tags run only after the program has set some help content or installed a callback, so programs that never use help tags never start the tag timer; a mouse-moved event starts or restarts it, and every user input event that leaves the queue hides the current tag.
  - The element under the pointer is the item under the pointer of a tracking session; otherwise the views from the deepest one under the pointer up to, but not including, the window's root view, and then the window. A window's bounds are its structure.
  - A callback asked with `kHMSupplyContent` receives a record initialised to the no-content record; a provided record whose content types are unknown counts as not provided.
  - `HMHideTagWithOptions` hides the tag in the model at once (a callback gets `kHMDisposeContent` then); only the window-session panel stays 0.75 seconds without `kHMHideTagImmediately`.
  - In window sessions the tag is a borderless panel at the status window level with the tooltip font; the inside sides centre it on the hot rectangle. Menu titles in the mirror carry no tooltip, since AppKit's menu bar titles have none; title content is stored.
  - The Help menu's help-book item opens the book with `NSHelpManager` (`registerBooksInBundle:` with the program's bundle, then `openHelpAnchor:inBook:` with `CFBundleHelpBookName`), standing in for `AHGotoPage` with a NULL book, whose host version would open 32Silicon's own bundle.
  - Nib help text is not attached: neither the menus nor the controls in the games' archives carry help keys, so their key names are unknown.
- **Phase 4.**
  - Resource names come from the guest's Resource Manager (`CountResources`, `GetIndResource` and `GetResInfo` with `SetResLoad(false)`), so they follow the resource chain the program sees; font families come from its Font Manager (`FMCreateFontFamilyIterator`, `FMGetFontFamilyName`), so the items match what the program's own iteration finds.
  - Font menu items carry the family name `FMGetFontFamilyName` gives, converted from Mac Roman, so `GetFontFamilyFromMenuSelection` of an item's text finds the same family. `CreateStandardFontMenu` lists every family the iterator returns; `AppendResMenu` and its relatives leave out names beginning with `.` or `%`, as for resources.
  - Items that `AppendResMenu`, `InsertResMenu`, `InsertFontResMenu` and `InsertIntlResMenu` make from font families remember their family too, like the standard font menu's.
  - A face's item is named by the CoreText style name of its font, or by Regular, Bold, Italic or Bold Italic from its QuickDraw style when the font has none. Hierarchical font submenus are by ID, inserted into the hierarchical portion, and `UpdateStandardFontMenu` deletes them before rebuilding.
  - `ContextualMenuSelect`'s help item, and the separator before it, are temporary items of the session; a temporary item is chosen without a command. A NULL menu with a help item gets a temporary menu holding only that item. A reference that is not a menu, or a session already running, gives `userCanceledErr`.
- **Phase 5.**
  - `kHIViewMenuContentID` has no value in the headers; 32Silicon provides it to programs as `{'menu', 0}`, the `HIMenuView` kind's signature and ID 0.
  - An open MDEF menu gets a 32-bit GWorld, made the current port during its messages, and a separate 32-bit premultiplied bitmap context, flipped to QuickDraw's orientation, as the messages' `CGContextRef`; both go away when the menu closes. The context is not over the port's pixels, a simplification while nothing presents the image.
  - `kMenuFindItemMsg` goes to an MDEF for the starting point and each mouse event even when the pointer is outside the menu's frame, so the definition decides; its `itemSelected` at release is the choice. `kMenuCalcItemMsg` is not sent: `GetMenuTrackingData` reports the rectangle the last `kMenuFindItemMsg` returned.
  - A failing `kMenuInitMsg` destroys the menu in the creating calls (`CreateCustomMenu`, `GetMenu` with a registered procID, `DuplicateMenu`); `SetMenuDefinition` with a failing initialization leaves the menu standard and returns the error.
  - Content views are made only when `HIMenuGetContentView` or `HIMenuGetItemView` asks for them. Standard menus keep the standard size and layout; only `kMenuDefClassID` menus take their size from the pull-down content view's `kEventControlGetOptimalBounds` and their item from its `kEventControlHitTest`. The `HIMenuView` class records each view's menu (and an item view's item) from its initialization event.
  - Left out: the AppKit presentation of custom content (`S32MenuItemView`). In window sessions MDEF and content-view menus, item views and custom-drawn items are mirrored as standard items with their text, while the MDEF still gets its messages and draws into the image during the session; custom-drawn items get no `kEventMenuDrawItem`, since standard menus have no image. No test or game uses custom menu content, and showing it needs a host view that presents the image and tracks the pointer inside `NSMenu`.

## History

- Specification and tests: the commit that adds this file, written from the sources above and the tree at `ae8f9e7`.
- Phase 1 implemented in `src/bridge/carbon_menus.m` (menus as HIObjects, items and every field accessor, metacharacters, command-ID searches, properties, `CopyMenuItemData`/`SetMenuItemData`, sizes, the menu list and root menu, menu bar handles, the application menu, `'MENU'`, `'MBAR'` and `'xmnu'`, the colour-table failures), from this specification. `carbon_menus_model`, `carbon_menus_classic` and `app_carbon_menus_resources` pass, and so does the controls family's `carbon_controls_views`.
- Phase 2 implemented in `src/bridge/carbon_menu_track.m` (tracking sessions over the model layout, `MenuSelect`, `PopUpMenuSelect`, hilites, tracking data, cancelling, command keys and the dispatcher's matching, enabling and idle enabling, item invalidation, menu bar visibility, the classic replay of host choices, scripted `menu:` and `command:`, `CreateStandardWindowMenu`), `carbon_menu_host.m` (the `NSMenu` mirror, host tracking, AppKit pop-ups, the Dock tile menu), `carbon_windows.m` (nib menus decoded into `MenuRef`s, `FindWindow`) and `carbon_events.m` (the amendments), with the amendments recorded in `carbon-ui.md` and `carbon-windows.md`. `carbon_menus_select` and `carbon_menus_nib` pass.
- Phase 3 implemented in `src/bridge/carbon_help.m` (help content and callbacks for controls, windows, menu titles and items, automatic tags on the input path with the tag delay, `HMDisplayTag` and hiding, the window-session tag panel, the Help menu, the balloon failures and the UPPs), with the menu mirror's tooltips. `carbon_help_tags` passes.
- Phase 4 implemented in `src/bridge/carbon_menu_extra.m` (resource-name menus, font menus and their selection, contextual menus and the help item, the plug-in failures, `InitContextualMenus` and `ProcessIsContextualMenuClient`). `carbon_menus_context` and `app_carbon_menus_resmenu` pass.
- Phase 5 implemented in `src/bridge/carbon_menu_defs.m` (custom definitions and their registration, the MDEF messages in sessions and sizing, the menu image, `EraseMenuBackground` and `ScrollMenuImage`, the `HIMenuView` and `HIStandardMenuView` classes, content and item views, the MDEF UPPs, `kHIViewMenuContentID`). `app_carbon_menus_mdef` passes.
- The menus part of amendment 5 of `icons.md` (menu item and title icons drawn through the icon calls in the mirror; `IconRef`s retained with `AcquireIconRef`, which now exists): implemented with that specification's Phase 3 in `carbon_menu_host.m`; the commit that adds this line. No test or expected line changed.
