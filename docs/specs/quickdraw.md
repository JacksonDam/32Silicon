# QuickDraw: specification

32-bit Carbon apps draw with QuickDraw: ports and offscreen graphics worlds, the pen, patterns, shapes, regions, `CopyBits`, pictures, colour tables, the Palette Manager and cursors. The 64-bit host has none of it. 32Silicon already has a subset, written for QuickTime (`docs/specs/quicktime.md`, Phase 1.4) and for text (`docs/specs/text-drawing.md`). This specification covers every other 32-bit-only function in `QuickdrawAPI.h`, `QDOffscreen.h`, `QuickdrawText.h`, `Palettes.h`, `PictUtils.h`, `QDPictToCGContext.h`, and the 32-bit-only Font Manager calls in `Fonts.h`. It extends the existing code; where it replaces something, the reason is given.

It follows the tier-2 process in [`docs/clean-room.md`](../clean-room.md). This document and the tests named below were written from allowed sources only.

## Rules for the implementation

- The same rules as [`quicktime.md`](quicktime.md#rules-for-the-implementation). Allowed:
  - this document and the tests in `tests/guest/` it names;
  - the SDK headers;
  - the Apple documentation listed under [Sources](#sources);
  - the repository's current tree;
  - running 32-bit apps under 32Silicon and reading their call traces.
- Not allowed:
  - disassembling, decompiling or class-dumping any Apple binary;
  - other reimplementations of QuickDraw (emulators, Executor, Darling, Wine and similar).
- Where this document is silent, follow the header comments and Apple's documentation. Where they are silent too, choose the simplest behaviour that keeps the documented invariants, and add it to [Decisions](#decisions).
- No app-specific code.

## What exists today

This is the state of `main` at `921ca16`, read from the current tree. Later sections refer to it.

- **Files.**
  - `src/bridge/qt_quickdraw.c`: GWorlds, pixel maps, devices, regions, colours, `CopyBits`/`CopyMask`/`CopyDeepMask`, `EraseRect`/`PaintRect`, the current port and the port side tables;
  - `src/bridge/qd_text.c`: the pen, `LineTo`/`Line`, and text;
  - `src/bridge/fonts.c`: the font family table;
  - `src/bridge/carbon_windows.m`: window ports, `SetPort`/`GetPort`, `GlobalToLocal`/`LocalToGlobal`, rectangle arithmetic, the main device, cursors, `QDBeginCGContext`;
  - `src/bridge/qt_pict.c`: PICT reading and `DrawPicture`;
  - `src/bridge/carbon_core.c`: Memory Manager handles. Each is an 8-byte master block `{data pointer, size}`, made by `s32_handle_new`. `src/bridge/handles.c` is something else: the opaque host-object handles at `0xF0000000`.
- **GWorld ports.** A GWorld is a 108-byte `CGrafPort` in guest memory. `create_gworld` fills:
  - `portPixMap`, a `PixMapHandle`;
  - `portVersion` `0xC001`;
  - `pnLocHFrac` `0x8000`;
  - `portRect`, the bounds;
  - `visRgn`, the bounds;
  - `clipRgn`, (-32767,-32767,32767,32767);
  - `rgbFgColor` black and `rgbBkColor` white;
  - `pnSize` (1,1), `pnMode` `patCopy`, `pnVis` 0;
  - `txMode` `srcOr`;
  - `fgColor` 33 and `bkColor` 30.

  `grafVars`, `bkPixPat`, `pnPixPat`, `fillPixPat` and `grafProcs` stay 0. The pen, colours and text state live in these fields. `chExtra` is the 4.12 value / 16, as `text-drawing.md` decided. A host list `struct gworld` maps each port to its pixel map, device and pixels.
- **Pixel maps** are 50-byte `PixMap` handles. Their fields:
  - `baseAddr` is guest memory aligned to 16 bytes, zeroed at creation;
  - `rowBytes` is `0x8000 |` the row length, capped at `0x3FFF`. The real row length, rounded up to 32 bytes, is kept on the host;
  - `pmVersion` is 4 and the resolution 72 dpi;
  - `pixelType` is 16 for direct pixels and 0 for indexed ones;
  - `cmpCount` is 3 or 1 and `cmpSize` is 8, 5 or the depth;
  - `pixelFormat` is set;
  - `pmTable` is a copy of the given table or the standard table for indexed pixels, and for direct pixels a 16-byte table whose `ctSeed` is the depth.
- **Devices.**
  - Each GWorld gets a 62-byte `GDevice` handle: `gdType` 2 for direct pixels and 0 otherwise, `gdFlags` `noDriver | gdDevType`, `gdPMap` the GWorld's pixel map, `gdRect` the bounds.
  - The main device comes from `device_handle()` in `carbon_windows.m`. Its `gdRect` is the screen size, and its pixel map has only `rowBytes`, `bounds` and `pixelSize` 32. Its `gdType` is 0.
  - `GetNextDevice` returns NULL.
- **Pixel formats** (`get_pixel`/`put_pixel`):
  - `k32ARGBPixelFormat`: bytes A R G B (the `NewGWorld` default);
  - `k32BGRAPixelFormat`: bytes B G R A;
  - `k32RGBAPixelFormat`;
  - `k24RGBPixelFormat`;
  - `k16BE555PixelFormat`: a big-endian word `0RRRRRGGGGGBBBBB`;
  - `k2vuyPixelFormat` and `kYUVSPixelFormat`;
  - `k8IndexedPixelFormat` and `k8IndexedGrayPixelFormat`, matched to the table by the nearest squared 8-bit distance;
  - 1 bit, read only from `BitMap`s: bit 7 is the leftmost pixel and 1 is black.

  `NewGWorld` accepts depths 0, 8, 16, 24, 32 and 40. It gives `cDepthErr` for 1, 2 and 4, and ignores its flags.
- **Window ports** are opaque handles (`struct cport` in `carbon_windows.m`). Their pixels live in a host `CGBitmapContext` the size of the window's content view, premultiplied-first in 32-bit host order, so the bytes are B G R A. That memory is not guest memory.
  - Flushing makes a `CGImage` of the context and marks the content view for display.
  - `GetPortPixMap` on a window port returns NULL.
  - `GetPortBitMapForCopyBits` returns the handle itself, and `CopyBits` recognises it.
  - Colours, clip, vis, text and pen state live in side tables (`port_colors`, `text_state`) keyed by the port.
- **`NSQuickDrawView` ports** are GWorlds marked as view ports, with dirty regions (`quicktime.md`, Phase 2c).
- **Regions.**
  - A rectangular or empty region is a 10-byte handle.
  - A non-rectangular one has `rgnSize` 12, its bounding box, and `0x7FFF`. Its rectangles are kept on the host in a hash table keyed by the handle.
  - Region arithmetic decomposes regions into bands of rectangles and is exact.
- **The current port.** There is one current port per thread once a thread sets one. Before that, a thread sees the last port any thread set. `GetPort` returns NULL before any port is set. `GetGWorld` then returns a hidden 32-bit "screen" GWorld with the main device. The current device is per thread.
- **Drawing.**
  - `EraseRect` and `PaintRect` fill with the background or foreground colour, clipped to the clip region only.
  - `LineTo` stamps the pen rectangle along a Bresenham line. Its pen modes are partly honoured: `patXor` and `notPatXor` invert, `patBic`, `notPatCopy` and `notPatOr` draw in the background colour, the rest in the foreground colour.
  - `CopyBits` scales by sampling at pixel centres and honours `srcCopy`, `transparent`, `ditherCopy` (ignored) and the mask region. Every other mode copies.
  - `CopyMask` copies where the mask's luminance is below 50%. `CopyDeepMask` blends by the mask's luminance.
  - Drawing writes 0xFF into the alpha byte of 32-bit pixels.
- **Pictures.** `qt_pict.c` decodes only the bitmap and QuickTime opcodes of PICT version 1 and 2 onto a white canvas, then `CopyBits` the canvas into `dstRect`. Picture data is big-endian.

## Model

### Guest-visible structures

These are the sizes and offsets in the 10.6 SDK headers for `-target i386`, measured with clang `offsetof`. Everything is 2-byte packed. Carbon makes `GrafPort`, `CGrafPort`, `GrafVars` and `MacRegion` opaque, so the first three were measured with `OPAQUE_TOOLBOX_STRUCTS 0`. `tests/guest/quickdraw_layout.c` prints them.

| Structure | Size | Fields (offset) |
|---|---|---|
| `CGrafPort` | 108 | device 0, portPixMap 2, portVersion 6, grafVars 8, chExtra 12, pnLocHFrac 14, portRect 16, visRgn 24, clipRgn 28, bkPixPat 32, rgbFgColor 36, rgbBkColor 42, pnLoc 48, pnSize 52, pnMode 56, pnPixPat 58, fillPixPat 62, pnVis 66, txFont 68, txFace 70, txMode 72, txSize 74, spExtra 76, fgColor 80, bkColor 84, colrBit 88, patStretch 90, picSave 92, rgnSave 96, polySave 100, grafProcs 104 |
| `GrafPort` | 108 | device 0, portBits 2 (a `BitMap`), portRect 16, visRgn 24, clipRgn 28, bkPat 32, fillPat 40, pnLoc 48, pnSize 52, pnMode 56, pnPat 58, pnVis 66, then as `CGrafPort` |
| `GrafVars` | 26 | rgbOpColor 0, rgbHiliteColor 6, pmFgColor 12, pmFgIndex 16, pmBkColor 18, pmBkIndex 22, pmFlags 24 |
| `BitMap` | 14 | baseAddr 0, rowBytes 4, bounds 6 |
| `PixMap` | 50 | baseAddr 0, rowBytes 4, bounds 6, pmVersion 14, packType 16, packSize 18, hRes 22, vRes 26, pixelType 30, pixelSize 32, cmpCount 34, cmpSize 36, pixelFormat 38, pmTable 42, pmExt 46 |
| `MacRegion` | 10+ | rgnSize 0, rgnBBox 2 |
| `Picture` | 10+ | picSize 0, picFrame 2 (both big-endian) |
| `MacPolygon` | 10+4n | polySize 0, polyBBox 2, polyPoints 10 |
| `GDevice` | 62 | gdRefNum 0, gdID 2, gdType 4, gdITable 6, gdResPref 10, gdSearchProc 12, gdCompProc 16, gdFlags 20, gdPMap 22, gdRefCon 26, gdNextGD 30, gdRect 34, gdMode 42, gdCCBytes 46, gdCCDepth 48, gdCCXData 50, gdCCXMask 54, gdExt 58 |
| `ColorTable` | 8+8n | ctSeed 0, ctFlags 4, ctSize 6 (entries − 1), ctTable 8 |
| `ColorSpec` | 8 | value 0, rgb 2 |
| `ITab` | 6+ | iTabSeed 0, iTabRes 4, iTTable 6 (2^(3·res) bytes) |
| `PixPat` | 28 | patType 0, patMap 2, patData 6, patXData 10, patXValid 14, patXMap 16, pat1Data 20 |
| `Cursor` | 68 | data 0, mask 32, hotSpot 64 |
| `CCrsr` | 96 | crsrType 0, crsrMap 2, crsrData 6, crsrXData 10, crsrXValid 14, crsrXHandle 16, crsr1Data 20, crsrMask 52, crsrHotSpot 84, crsrXTable 88, crsrID 92 |
| `PenState` | 18 | pnLoc 0, pnSize 4, pnMode 8, pnPat 10 |
| `QDProcs` | 52 | textProc … putPicProc, 13 pointers |
| `CQDProcs` | 80 | the 13 of `QDProcs`, then opcodeProc 52, newProc1 56, glyphsProc 60, printerStatusProc 64, newProc4–6 |
| `OpenCPicParams` | 24 | srcRect 0, hRes 8, vRes 12, version 16, reserved1 18, reserved2 20 |
| `Palette` | 16+16n | pmEntries 0, pmDataFields 2, pmInfo 16 (`ColorInfo`: ciRGB 0, ciUsage 6, ciTolerance 8, ciDataFields 10) |
| `PictInfo` | 104 | version 0, uniqueColors 2, thePalette 6, theColorTable 10, hRes 14, vRes 18, depth 22, sourceRect 24, textCount 32 … commentCount 72, uniqueComments 76, commentHandle 80, uniqueFonts 84, fontHandle 88, fontNamesHandle 92 |
| `CustomXFerRec` | 40 | version 0, srcPixels 4, destPixels 8, resultPixels 12, refCon 16, pixelSize 20, pixelCount 24, firstPixelHV 28, destBounds 32 |

- **Byte order.** All of these are native (little-endian) in guest memory. That includes region data, polygons, colour tables, pixel patterns and cursors. The exceptions:
  - picture data (`Picture` handles and PICT files), which is big-endian. `QDGetPictureBounds` exists because `picFrame` must be byte-swapped (Universal Binary Programming Guidelines);
  - `'ppat'`, `'crsr'`, `'PAT '`, `'PAT#'`, `'clut'` and `'pltt'` resource data, which is big-endian and converted when loaded;
  - pixels, which follow their `pixelFormat`.
- **Every structure a guest can reach lives in guest memory**: ports, pixel maps, devices, regions, polygons, pictures, colour tables, pixel patterns, cursors and palettes. Each lives in a Memory Manager handle where the API hands out a handle, so `GetHandleSize`, `HandToHand` and `DisposeHandle` work on all of them. Host-side side tables may cache things, but they must never be the only copy of guest-visible state.

### Pixels

- **Formats.**
  - Depths 1, 2 and 4 are indexed.
  - Depth 8 is indexed: `k8IndexedPixelFormat`, or `k8IndexedGrayPixelFormat` for gray tables.
  - Depth 16 is direct: `k16BE555PixelFormat`, a big-endian word `0RRRRRGGGGGBBBBB`, or `k16LE555PixelFormat`, the same word little-endian.
  - Depth 32 is direct: `k32ARGBPixelFormat`, bytes 0xFF R G B, or `k32BGRAPixelFormat`, bytes B G R 0xFF.
  - Indexed pixels pack the leftmost pixel into the high-order bits of each byte.
- **Which format `NewGWorld` picks.** It makes the big-endian formats unless `kNativeEndianPixMap` is in its flags. Then it makes the native ones, which on Intel are `k16LE555PixelFormat` and `k32BGRAPixelFormat` (Universal Binary Programming Guidelines, "GWorlds").
- **Conversions.** These are documented in Figures 4-5 to 4-8 of *Imaging With QuickDraw*:
  - an `RGBColor` becomes a 32-bit pixel by the high 8 bits of each component, and a 16-bit pixel by the high 5 bits;
  - a 32-bit pixel becomes an `RGBColor` by doubling each byte (`0x32` → `0x3232`);
  - a 16-bit pixel becomes one by three copies of each 5-bit component and its top bit (`c<<11 | c<<6 | c<<1 | c>>4`).
- **Indexed pixels** go through the colour table: index to RGB from the table, RGB to index by the [Color Manager](#phase-3-gworlds-pixel-maps-colour-tables-devices-the-color-and-palette-managers).
- **The unused byte.** The documented 32-bit pixel value leaves its high byte unused (Figure 4-5). Drawing writes 0xFF there, as the current code and `text-drawing.md` do, so ports composite opaquely. `CopyBits` `srcCopy` between two 32-bit pixel maps copies the byte. The `fgColor`/`bkColor` fields hold the pixel value with that byte 0.
- **The standard colour tables** are `GetCTable(depth)` and `GetCTable(32 + depth)` for gray:
  - 8-bit colour is the table `standard_ctab` builds today: entry 0 white, a 6×6×6 cube, then red, green, blue and gray ramps, then black at 255;
  - the gray tables run from white at 0 to black at the last entry in equal steps;
  - 1-bit is white and black;
  - 2-bit colour (66) is white, the highlight colour, 50% gray and black;
  - 4-bit colour (68) is white, the eight `QDColors` (Table 4-4), then the decided entries under [Decisions](#decisions), and black last.

  `GetCTable` with `64 + depth` gives the same tables as `depth`. Any other ID reads a `'clut'` resource.

### Coordinates and the pen

- **Points and pixels.** Coordinates are integers on a plane from -32768 to 32767. Points lie on grid lines, and pixels lie between them: pixel (h, v) is below and to the right of point (h, v) (*Imaging With QuickDraw*, Figure 1-5). A rectangle (top, left, bottom, right) contains the pixels h ∈ [left, right), v ∈ [top, bottom). It is empty when bottom ≤ top or right ≤ left.
- **Local and global coordinates.** Each port has local coordinates. The top-left of its pixel map's `bounds` is the distance from the local origin to the global origin, so global = local − bounds.topLeft (chapter 2, "Bitmaps").
  - A GWorld's pixel map bounds start as the `boundsRect` given to `NewGWorld`.
  - A window port's start as (0,0) at the content's top-left. There, global = local + the content's top-left in global coordinates − portRect.topLeft. This is what `GlobalToLocal` already does for windows, extended for `SetOrigin`.
  - `LocalToGlobal`, `GlobalToLocal` and the `QDLocalToGlobal*`/`QDGlobalToLocal*` calls all use these rules.
- **The pen** has a location, a size, a pattern (`pnPixPat`, a bit or pixel pattern), a pattern mode and a visibility count (`pnVis`). The pen hangs below and to the right of its location.
  - **Lines.** `LineTo(h, v)` paints every pixel the pen rectangle covers as its top-left moves from the pen location to (h, v) along the line, and leaves the pen at (h, v). A line of length 0 paints one pen rectangle. Horizontal and vertical lines are exact. Other lines step along a Bresenham line (the current code).
  - **Frames.** A framed rectangle, oval, round rectangle, arc or region is drawn "just inside" the shape: the outline is as wide as the pen and as tall as the pen.
  - **When nothing draws.** A pen whose width or height is 0 draws nothing, and so does one with `pnVis` < 0. A pen whose `pnMode` is a source mode (0–7, or 32–39 without `patCopy` added) draws nothing (`PenMode`). Arithmetic modes are allowed for the pen.
  - **The initial pen** is size (1,1), the black pattern, `patCopy`, `pnVis` 0, at (0,0).
- **`pnLocHFrac`** is the fractional part of the pen's horizontal location, `0x8000` at first. Only text uses it.

### Ports, the current port and the current device

- **Kinds of port.** A port is a GWorld (a `CGrafPort` in guest memory), a window port (an opaque handle, see below) or a port from `CreateNewPort` (a `CGrafPort` in guest memory with no pixels of its own). Every port is a colour port: `IsPortColor` is true, and `portVersion`'s high two bits are set.
- **Window ports in guest memory.** From Phase 3, a window port's pixels also live in guest memory, so `GetPortPixMap`, `LockPortBits` and direct pixel access work on them; see [Phase 3](#phase-3-gworlds-pixel-maps-colour-tables-devices-the-color-and-palette-managers).
- **The current port** is per thread, as decided in `quicktime.md`: a thread that never set a port sees the last port set by any thread. `GetPort`, `SetPort`, `GetGWorld`, `SetGWorld`, `QDSwapPort` and `GetQDGlobalsThePort` share it.
- **The current device** is per thread too.
  - `SetGWorld(port, gdh)` with a GWorld makes that GWorld's device current and ignores `gdh`.
  - With any other port, it makes `gdh` current, or the main device when `gdh` is NULL. This is what `qt_quickdraw.c` already does.
  - `SetGDevice` changes only the device.
- **The device list** is one device, the main device. It describes the host's main screen: 32-bit direct, `gdType` `directType` (2), and `gdFlags` with `gdDevType`, `ramInit`, `mainScreen`, `allInit`, `screenDevice` and `screenActive`. Its pixel map is a full `PixMap` with `pixelType` 16, `pixelSize` 32, `cmpCount` 3, `cmpSize` 8, `k32BGRAPixelFormat` and a NULL base address. `gdRect` is the screen's size at (0,0). GWorld devices are never in the list.
- **`OpenRgn`, `OpenPoly` and `OpenPicture`** record into the port that was current when they were called. Calling `SetPort` to another port pauses the recording until that port is current again (`OpenRgn`).

### Regions

- **What callers can rely on.** A region handle holds `rgnSize` (UInt16) and `rgnBBox`. These rules hold for every region (chapter 2, "Region"):
  - rectangular and empty regions are exactly 10 bytes;
  - an empty region's box is (0,0,0,0);
  - the box is the tightest rectangle around the region;
  - `rgnSize` equals the handle size, and is above 10 exactly when the region is not rectangular.
- **The data after the box** is this implementation's choice. It must be self-contained in the handle, so that `HandToHand`, `RgnToHandle`/`HandleToRgn` and copies made with `BlockMove` give the same region. The format, a decision: little-endian `int16` words after the box, one band after another, each `top bottom count left₁ right₁ … left_count right_count`, then `0x7FFF`.
  - Bands go top to bottom and don't overlap.
  - The spans in a band are sorted, disjoint and not touching.
  - Two adjacent bands with the same spans are merged.

  This canonical form makes equal regions identical byte for byte.
- **Limits.** A result that would exceed 32766 bytes sets `QDError` to `regionTooBigError` (-147) and makes the destination empty. `CloseRgn` does the same.
- **This replaces the host-side table.** The rectangles of non-rectangular regions now live in the handle instead of in `qt_quickdraw.c`'s table, because a copy of the handle has to be the same region (Correction 11).
- **Region arithmetic.** It stays exact on the pixel grid, as today. `RectInRgn` may keep answering from the bounding box: Inside Macintosh allows it.

### Colours, patterns and transfer modes

- **Each port has**:
  - a foreground and a background colour (`rgbFgColor`/`rgbBkColor`, with `fgColor`/`bkColor` holding their pixel values for the port's pixel map);
  - an op colour (`rgbOpColor`, black at first, Table 4-3);
  - a highlight colour (`rgbHiliteColor`, from `LMGetHiliteRGB` at first);
  - a pen pattern, a background pattern and a fill pattern (`pnPixPat`, `bkPixPat`, `fillPixPat`).

  The colours live in `grafVars`, a handle to a `GrafVars` record that every port gets when it is created.
- **Bit patterns** are 8×8 bits. A 1 bit is "black" and a 0 bit "white". They draw relative to the local coordinate origin shifted by the port's pattern origin (`QDSetPatternOrigin`): pixel (h, v) takes row (v + origin.v) mod 8 and bit 7 − ((h + origin.h) mod 8). This matches the header's own examples: a rectangle (3,3,8,8) shows the pattern's bottom-right 5×5 part, and a pattern origin of (−10,−10) after `SetOrigin(10,10)` realigns the pattern with the content.
- **Pixel patterns** (`patType` 1) tile their pixel map the same way, with its width and height, which are powers of 2. They ignore the pattern mode and the colours (*Imaging With QuickDraw*, `PenMode`).
  - `patType` 0 is a bit pattern held in `pat1Data`.
  - `patType` 2 (`MakeRGBPat`) is a solid colour on direct pixel maps. On indexed ones it is a dither pattern of the nearest colours, with up to four colours in an 8×8 tile.
- **Pattern modes** (Table 3-1 and `PenMode`), applied where the pattern bit is 1 ("black") or 0 ("white"):

| Mode | Black bit | White bit |
|---|---|---|
| `patCopy` 8 | foreground | background |
| `patOr` 9 | foreground | unchanged |
| `patXor` 10 | invert | unchanged |
| `patBic` 11 | background | unchanged |
| `notPatCopy` 12 | background | foreground |
| `notPatOr` 13 | unchanged | foreground |
| `notPatXor` 14 | unchanged | invert |
| `notPatBic` 15 | unchanged | background |

  - Inverting a direct pixel complements each component. Inverting an indexed pixel complements its index (`2^depth − 1 − index`).
  - The `PenMode` text that says `patOr` "inverts" contradicts Table 3-1 and Table 4-1. This specification follows the tables.
- **Source modes** (`CopyBits`, `CopyDeepMask`, text) work per colour component. *s* is the source component scaled to 0–1, *f* and *b* are the foreground and background components, and *d* is the destination (Table 4-1 and the `CopyBits` mode list):
  - `srcCopy`: d = f·(1−s) + b·s. With a black foreground and a white background, this is a plain copy. It is the "colorize" step of Figure 4-12.
  - `srcOr`: d = d·s + f·(1−s).
  - `srcBic`: d = d·s + b·(1−s).
  - `notSrcCopy`: d = b·(1−s) + f·s.
  - `notSrcOr`: d = d·(1−s) + f·s.
  - `notSrcBic`: d = d·(1−s) + b·s.
  - `srcXor`: d = d XOR (NOT s), on the stored component bits. A black source inverts and a white one leaves the destination alone.
  - `notSrcXor`: d = d XOR s.
  - Adding `ditherCopy` (64) changes nothing on direct destinations. On indexed ones, a decision: no dithering.
- **Arithmetic modes** ("Arithmetic Transfer Modes") work on each component of the stored pixel: 8 bits for 32-bit pixels, 5 for 16-bit, and the colour table's 16 bits for indexed pixels. The op colour is reduced to the same precision by its high bits. None of them colorize.
  - `blend` 32: d = s·w + d·(1−w), with w the op colour component as a fraction of 65535.
  - `addPin` 33: d = min(s + d, op).
  - `addOver` 34: d = (s + d) mod 2^n.
  - `subPin` 35: d = max(d − s, op).
  - `transparent` 36: d = s unless the source pixel equals the background colour.
  - `addMax` 37: max(s, d).
  - `subOver` 38: (d − s) mod 2^n.
  - `adMin` 39: min(s, d).
  - On 1-bit destinations they become `srcCopy`, `srcXor`, `srcBic` or `srcOr` as Table 4-2 says.
  - Pattern drawing with an arithmetic mode uses the pattern's colour (foreground or background by bit) as the source.
- **`hilite`** (50), or a cleared bit 0 of `HiliteMode` before an invert or `patXor`/`srcXor` operation, exchanges colours: where the source or pattern is black, a destination pixel equal to the background colour becomes the highlight colour, and one equal to the highlight colour becomes the background colour. Other pixels are unchanged. After every drawing operation QuickDraw sets bit 0 of `HiliteMode` again ("Highlighting"). `LMGetHiliteMode` starts at 0xFF.
- **Masks** (`CopyMask`, `CopyDeepMask`) work per component: d = (1 − m)·s + m·d, with *m* the mask component as a fraction of 1. A 1-bit mask copies where its bit is 1.
- **The eight basic colours.**
  - `ForeColor` and `BackColor` take one of the classic colour constants and set the port's RGB colour to the matching `QDColors` entry (Table 4-4): black 0000 0000 0000, yellow FC00 F37D 052F, magenta F2D7 0856 84EC, red DD6B 08C2 06A2, cyan 0241 AB54 EAFF, green 0000 64AF 11B0, blue 0000 0000 D400, white FFFF FFFF FFFF.
  - Other values are mapped by their colour-plane bits, a decision. Bits 6, 7 and 8 are yellow, magenta and cyan, and give index cyan·4 + magenta·2 + yellow when any is set. Otherwise the value is white when bit 1 (inverse) is set and bit 5 (black) is clear, and black in every other case.
  - `LMGetQDColors` returns a handle to a `ColorTable` of these eight colours, indexed 0–7 in Table 4-4's order.

### Clipping

- **Shape drawing**, text, lines and `ScrollRect` are clipped to: the port's pixel map bounds ∩ portRect ∩ visRgn ∩ clipRgn (`PortSize`: "all drawing occurs only in the intersection of the boundary rectangle and the port rectangle, after being cropped to the visible region and the clipping region").
- **`CopyBits`, `CopyMask` and `CopyDeepMask`** are clipped to the destination pixel map's bounds and to the mask region. When the destination is the current port's pixels, they are also clipped to that port's clipRgn ∩ visRgn. They are not clipped to portRect.
- **Defaults.** A port's clipRgn starts as (-32768,-32768,32767,32767). Its visRgn starts as the GWorld's bounds, or for a window port its content rectangle.

### QDError

`QDError()` returns the result of the last QuickDraw call that reports one, per thread, `noErr` at first. These calls set it:

- `NewGWorld`, `UpdateGWorld`, `NewScreenBuffer` and `NewTempScreenBuffer`;
- the region calls that can fail (`regionTooBigError` -147);
- `BitMapToRegion` (`pixmapTooDeepErr` -148, `rgnTooBigErr` -500);
- `CopyBits` and its relatives (-143 when memory runs out);
- `DrawPicture` (`noMemForPictPlaybackErr` -145);
- the Color Manager (`cMatchErr` -150, `cRangeErr` -153, `cProtectErr` -154, `cDevErr` -155, `cResErr` -156, `cDepthErr` -157);
- `SaveEntries`/`RestoreEntries` (`colReqErr`);
- `SetQDError`, which sets it directly.

Drawing calls that cannot fail leave it unchanged.

## Phases

Each phase ends with its tests passing (rename the `.expected.pending` file to `.expected`), `make test` passing and the harness sweep unchanged. The phases are ordered by how often apps use the calls: shapes and colour first, then regions and copying, then the offscreen machinery, pictures, bottlenecks and cursors, and finally text.

Functions are in three classes:

- **behaviour**: described in the phase;
- **documented failure**: an exact result for something that cannot be meaningful here, in the [table](#documented-failures);
- **trivial**: in the [table](#trivial).

The phase lists name every function the tier-2 list calls missing. Their "Also" lines name the functions the host still exports in these headers; those are reimplemented too, because they take guest structures (see [Counts](#counts)).

### Phase 1: the drawing model

**Behaviour** (73): `FrameRect`, `FillRect`, `InvertRect`, `FrameOval`, `PaintOval`, `EraseOval`, `InvertOval`, `FillOval`, `FrameRoundRect`, `PaintRoundRect`, `EraseRoundRect`, `InvertRoundRect`, `FillRoundRect`, `FrameArc`, `PaintArc`, `EraseArc`, `InvertArc`, `FillArc`, `OpenPoly`, `ClosePoly`, `KillPoly`, `OffsetPoly`, `FramePoly`, `PaintPoly`, `ErasePoly`, `InvertPoly`, `FillPoly`, `MapPoly`, `PenPat`, `BackPat`, `HidePen`, `ShowPen`, `GetPortPenSize`, `SetPortPenSize`, `GetPortPenMode`, `SetPortPenMode`, `GetPortPenVisibility`, `OpColor`, `HiliteColor`, `GetPortOpColor`, `SetPortOpColor`, `GetPortHiliteColor`, `GetCPixel`, `SetCPixel`, `GetPixel`, `QDSetPatternOrigin`, `QDGetPatternOrigin`, `QDSwapPort`, `QDError`, `SetQDError`, `GetQDGlobalsBlack`, `GetQDGlobalsWhite`, `GetQDGlobalsGray`, `GetQDGlobalsLightGray`, `GetQDGlobalsDarkGray`, `GetQDGlobalsRandomSeed`, `SetQDGlobalsRandomSeed`, `GetQDGlobalsScreenBits`, `Random`, `StuffHex`, `DeltaPoint`, `deltapoint`, `PackBits`, `UnpackBits`, `LMGetHiliteMode`, `LMSetHiliteMode`, `LMGetHiliteRGB`, `LMSetHiliteRGB`, `SetPortTextFont`, `SetPortTextSize`, `SetPortTextFace`, `SetPortTextMode`, `IsPortColor`.
Also: `AddPt`, `SubPt`, `SetPt`, `EqualPt`, `Pt2Rect`, `PtToAngle`, `SlopeFromAngle`, `AngleFromSlope`, `MapPt`, `MapRect`, `ScalePt`.

- **The verbs.** Every shape has the five verbs frame, paint, erase, invert and fill (`GrafVerb` 0–4). Each high-level call reaches the port's bottleneck for its shape: `rectProc`, `rRectProc`, `ovalProc`, `arcProc`, `polyProc` or `rgnProc` (Phase 5; the `Std` routines until then). Each verb draws as follows:
  - **frame**: the shape minus the shape inset by the pen size, with the pen pattern and mode. For a polygon, its lines are drawn with the pen instead.
  - **paint**: the shape's interior, with the pen pattern and mode.
  - **erase**: the background pattern in `patCopy`.
  - **invert**: complements the pixels (or exchanges the highlight and background colours when highlighting is on).
  - **fill**: the given pattern in `patCopy`. `Fill*` stores it as the port's fill pattern first. `FillC*` takes a pixel pattern.
  - None of them move the pen.
  - While a region is being defined, frame calls (except arcs) add the shape's outline to the region and draw nothing ([Phase 2](#phase-2-regions-bit-copying-scrolling-ports-and-clipping)). While a polygon is being defined, lines add points.
- **Geometry**, decisions within the documented properties:
  - **Ovals.** An oval is the set of pixels whose centres (h + ½, v + ½) satisfy ((x − cx)/a)² + ((y − cy)/b)² ≤ 1. Here (cx, cy) is the rectangle's centre, and *a* and *b* are half its width and height. So the oval touches all four sides of its bounding rectangle and is symmetric about both axes.
  - **Rounded rectangles.** The rectangle with each corner replaced by a quarter of the oval `ovalWidth` × `ovalHeight`, placed in that corner. Ovals larger than the rectangle are clamped to it.
  - **Arcs and wedges.** A wedge is the oval's pixels whose angle lies in [start, start + arc) (or (start + arc, start] for a negative arc). The angle of pixel centre p is `PtToAngle(r, p)` extended to fractions. An arc is the oval's frame limited the same way. Angles are measured clockwise from 12 o'clock, relative to the rectangle, so a line through its upper-right corner is at 45°. Angles beyond ±360 are taken modulo 360, and arcs of 360° or more cover the whole oval.
  - **Polygons** paint by even-odd parity of pixel centres. Painting stays strictly inside the polygon. Framing draws its lines with the pen, so it reaches pen-size pixels past the bottom and right edges (`FramePoly`).
  - **Regions** are their pixels.
- **Polygons.**
  - `OpenPoly` returns a new polygon handle, hides the pen and starts collecting into the current port (`polySave`). `LineTo`/`Line` each add a point. The first point is the pen location when the first line is added. `ClosePoly` shows the pen and computes `polyBBox`.
  - `polySize` = 10 + 4 × points. The points are absolute local coordinates.
  - `OffsetPoly` moves the points and the box.
  - `MapPoly` maps each point with `MapPt` and recomputes the box.
  - `KillPoly` disposes of the handle.
- **The pen.**
  - `HidePen` and `ShowPen` decrement and increment `pnVis`.
  - `PenPat(pat)` makes the pen pattern a bit pattern.
  - `GetPenState` returns the pen pattern's `pat1Data`. `SetPenState` sets it (Correction 4).
  - `PenNormal` resets the size, pattern and mode, not the location.
  - `BackPat` sets the background pattern.
  - The `GetPortPen*`/`SetPortPen*` accessors read and write the same fields as the current-port calls.
- **Colours.**
  - `RGBForeColor`/`RGBBackColor` keep storing the exact 16-bit components, and also store the pixel value in `fgColor`/`bkColor`.
  - `OpColor` and `HiliteColor` set the port's op and highlight colours. `GetPortOpColor`/`SetPortOpColor`/`GetPortHiliteColor` read and write them.
  - `GetCPixel` returns the pixel's colour by the conversions above. `SetCPixel` stores the nearest pixel value. Neither is clipped, but both are limited to the pixel map's bounds.
  - `GetPixel` is true when the pixel is black (all components 0, or the index of black).
  - `LMGetHiliteRGB` starts as the host's selected-text colour converted to 16-bit components, or FFFF FFFF 0000 when there is none. `LMSetHiliteRGB` changes it for ports created afterwards.
- **Text accessors.** `SetPortTextFont`, `SetPortTextSize`, `SetPortTextFace` and `SetPortTextMode` set the fields `TextFont`, `TextSize`, `TextFace` and `TextMode` already set, on a given port.
- **`QDSwapPort(new, &old)`** sets the port, stores the previous one (if `old` is non-NULL), and returns whether they differ.
- **Globals.**
  - `GetQDGlobalsWhite` is all 0 bits and `GetQDGlobalsBlack` all 1 bits.
  - `GetQDGlobalsLightGray` is `88 22 88 22 88 22 88 22` and `GetQDGlobalsDarkGray` is `77 DD 77 DD 77 DD 77 DD` (Listing A-5).
  - `GetQDGlobalsGray` is `AA 55 AA 55 AA 55 AA 55`, a decision: a 50% checkerboard.
  - Each copies into its argument and returns the argument.
  - `GetQDGlobalsScreenBits` describes the main screen: `bounds` = the main device's `gdRect`, `rowBytes` with the pixel-map flag, a NULL `baseAddr`.
- **`Random`** returns a value in −32767…32767 that depends only on `randSeed`, which starts at 1 (*Operating System Utilities*). A decision:
  - `randSeed` = (`randSeed` × 16807) mod 2147483647, treated as unsigned 31-bit;
  - the result is the low 16 bits as a signed value, with −32768 returned as 0.

  `GetQDGlobalsRandomSeed`/`SetQDGlobalsRandomSeed` read and write `randSeed`.
- **Points and rectangles.**
  - `AddPt`, `SubPt`, `SetPt`, `EqualPt` and `Pt2Rect` behave as chapter 2 and chapter 3 say.
  - `DeltaPoint(a, b)` returns a − b with h in the low word and v in the high word. `deltapoint` takes pointers.
  - `PtToAngle` returns 0–359 as described.
  - `SlopeFromAngle(angle)` returns dh/dv as `Fixed`, positive up and to the right (0° → 0, 45° → −1.0 in screen coordinates, since v grows down). `AngleFromSlope` is its inverse, with the angle in 1–180.
  - `MapPt` maps h to dst.left + (h − src.left) × width(dst) / width(src), with C integer division, and the same for v.
  - `MapRect` maps both corners.
  - `ScalePt` scales a size by the ratio of the rectangles, with a minimum of (1,1).
- **`StuffHex(ptr, s)`** stores the hexadecimal digits of the Pascal string `s` as bytes, two digits per byte, in either case.
- **`PackBits(&src, &dst, srcBytes)`** and **`UnpackBits(&src, &dst, dstBytes)`** implement TN1023.
  - A run of three or more equal bytes is packed as (1 − count, byte) with up to 128 per run. Everything else is literal (count − 1, bytes…) with up to 128 per block.
  - Both advance the pointers.
  - `UnpackBits` skips a −128 flag byte.
  - The output is exactly TN1023's example.
- **`QDError`/`SetQDError`**: see [QDError](#qderror).
- **How this fits the existing code.**
  - `PaintRect`, `EraseRect`, `LineTo` and `Line` move onto the shared drawing path, so they honour patterns, modes, pen visibility and clipping (Corrections 2–4).
  - `ForeColor`/`BackColor` use the table above (Correction 1).
  - `PenMode`, `PenSize`, `GetPen`, `MoveTo`, `Move`, `PenNormal`, `GetPenState`/`SetPenState`, `RGBForeColor`, `GetForeColor` and the rectangle calls keep their behaviour.

### Phase 2: regions, bit copying, scrolling, ports and clipping

**Behaviour** (44): `OpenRgn`, `CloseRgn`, `FrameRgn`, `PaintRgn`, `EraseRgn`, `InvertRgn`, `FillRgn`, `ScrollRect`, `SeedFill`, `CalcMask`, `SeedCFill`, `CalcCMask`, `ClipRect`, `SetOrigin`, `PortSize`, `MovePortTo`, `SetPortBits`, `SetPortPix`, `GetPortSpExtra`, `GetPortChExtra`, `GetPortFracHPenLocation`, `SetPortFracHPenLocation`, `IsPortRegionBeingDefined`, `IsPortPolyBeingDefined`, `IsPortVisibleRegionEmpty`, `IsPortClipRegionEmpty`, `SectRegionWithPortClipRegion`, `SectRegionWithPortVisibleRegion`, `SwapPortRegionSaveHandle`, `SwapPortPolySaveHandle`, `QDGlobalToLocalPoint`, `QDLocalToGlobalPoint`, `QDGlobalToLocalRect`, `QDLocalToGlobalRect`, `QDGlobalToLocalRegion`, `QDLocalToGlobalRegion`, `QDSaveRegionBits`, `QDRestoreRegionBits`, `QDDisposeRegionBits`, `CreateNewPort`, `DisposePort`, `LockPortBits`, `UnlockPortBits`, `SyncCGContextOriginWithPort`.
Also: `BitMapToRegion`, `RgnToHandle`, `HandleToRgn`, `MapRgn`, `QDRegionToRects`, `ClipCGContextToRegion`, `IsValidRgnHandle`; trivial: `NewRegionToRectsUPP`, `DisposeRegionToRectsUPP`, `InvokeRegionToRectsUPP`.

- **Defining regions.**
  - `OpenRgn` hides the pen and starts collecting outlines into the current port (`rgnSave` non-NULL).
  - The outlines are the boundaries of framed rectangles, ovals, round rectangles, polygons and regions, and lines. Arcs are not collected.
  - `CloseRgn(rgn)` shows the pen and stores the region. Its pixels are the points enclosed an odd number of times by the collected boundaries, so disjoint framed shapes unite and a closed loop of lines encloses its interior.
  - A NULL `rgnSave` (through `SwapPortRegionSaveHandle`) pauses collection.
  - `IsPortRegionBeingDefined` is `rgnSave != NULL`. `IsPortPolyBeingDefined` is `polySave != NULL`.
- **Region drawing.**
  - `FrameRgn` draws the region minus `InsetRgn(region, pen width, pen height)`, which is how *Inside Macintosh* builds it from `CopyRgn`, `InsetRgn` and `DiffRgn`.
  - `PaintRgn`, `EraseRgn`, `InvertRgn` and `FillRgn` draw the region's pixels with the verbs of Phase 1.
- **Region arithmetic.**
  - `InsetRgn` on any region moves every boundary inward: a pixel stays when the (2·dh+1)×(2·dv+1) box around it is inside the region. Negative values grow the region by the same box.
  - `MapRgn` maps each band edge and span edge with `MapPt` and recomputes the region.
  - `BitMapToRegion(rgn, bits)` makes the region of the 1 bits of a `BitMap` or 1-bit `PixMap`. A deeper pixel map gives `pixmapTooDeepErr` (-148).
  - `RgnToHandle(rgn, h)` copies the region's bytes into `h`, and `HandleToRgn(h, rgn)` copies them back.
  - `QDRegionToRects(rgn, dir, proc, data)` calls `proc` with `kQDRegionToRectsMsgInit`, then `kQDRegionToRectsMsgParse` once per rectangle of the banded form in the order `dir` asks for (top-left first by default), then `kQDRegionToRectsMsgTerminate`. It stops early and returns `proc`'s first non-zero result.
  - `IsValidRgnHandle` is true for a non-NULL handle whose `rgnSize` equals its size and whose data is well formed.
  - `ClipCGContextToRegion(gc, portRect, rgn)` clips a CoreGraphics context to the region's rectangles, flipped about `portRect` (y up).
- **Copying.**
  - `CopyBits`, `CopyMask` and `CopyDeepMask` gain every source and arithmetic mode, colorizing, per-component masks and current-port clipping (Corrections 5–7).
  - **Scaling.** With equal-sized rectangles they copy exactly. When scaling up, every destination pixel takes the source pixel under its centre. When scaling down onto a direct destination, each destination pixel is the average of the source pixels it covers (chapter 4, "Dithering"). This is exact for uniform blocks.
  - **Depth conversion** uses the conversions in [Pixels](#pixels).
  - **The current port.** `CopyBits` into the current port goes through its `bitsProc` (Phase 5). `CopyMask` and `CopyDeepMask` don't.
  - **`ScrollRect(r, dh, dv, updateRgn)`** moves the pixels inside r ∩ the clip, ∩ the vis and ∩ the bounds by (dh, dv). It fills the vacated part of r with the background pattern and sets `updateRgn` (if non-NULL) to that part. The pen and clip don't move.
- **Seed fills.**
  - `SeedFill(src, dst, srcRow, dstRow, height, words, seedH, seedV)` writes 1s where white (0) pixels are connected to the seed through white pixels.
  - `CalcMask(src, dst, srcRow, dstRow, height, words)` writes 1s where no path of white pixels reaches the rectangle's edge.
  - Connectivity is 4-connected (a decision). Neither is clipped, and neither is recorded into pictures.
  - `SeedCFill`/`CalcCMask` do the same on pixel maps. A pixel counts as "white" when its colour exactly equals the seed pixel's colour (`SeedCFill`), or for `CalcCMask` when it is not `seedRGB`.
  - A `matchProc` replaces the comparison: it is called with the pixel's `RGBColor` and a position, and returns true for "matches".
  - The result goes into a `BitMap` (1 = mask).
- **Port geometry.**
  - `ClipRect(r)` sets the clip region to r.
  - `SetOrigin(h, v)` offsets portRect, the pixel map's bounds and the visRgn so that portRect's top-left becomes (h, v). It leaves the clip region, the pen and the pixels alone.
  - `PortSize(w, h)` sets portRect's size, keeping its top-left.
  - `MovePortTo(left, top)` puts portRect's top-left at bounds.topLeft + (top, left), keeping its size.
- **Port pixels.**
  - `SetPortPix(pm)` sets `portPixMap`.
  - `SetPortBits(bm)` makes the current port draw into the bitmap. It sets `portPixMap` to a 1-bit pixel map (`k1MonochromePixelFormat`, the 1-bit gray table) describing `bm`. A `bm` whose `rowBytes` has the pixel-map flags is used as a pixel map.
- **Accessors.**
  - `GetPortSpExtra`, `GetPortChExtra`, `GetPortFracHPenLocation`, `SetPortFracHPenLocation` read and write the port fields.
  - `IsPortVisibleRegionEmpty`/`IsPortClipRegionEmpty` test the regions.
  - `SectRegionWithPortClipRegion`/`SectRegionWithPortVisibleRegion` intersect a region in place.
  - `SwapPortPolySaveHandle` and `SwapPortRegionSaveHandle` swap the save handles and return the old ones.
- **Coordinate calls.** `QDGlobalToLocalPoint`, `QDLocalToGlobalPoint`, and the `Rect` and region forms, convert on the given port without changing the current port. They return their argument.
- **Region bits.**
  - `QDSaveRegionBits(rgn)` copies the current port's pixels under the region's bounding box into a new opaque reference.
  - `QDRestoreRegionBits(rgn, bits)` puts back the pixels inside the region and disposes of the reference.
  - `QDDisposeRegionBits` disposes of it.
  - NULL arguments give `paramErr`.
- **Created ports.**
  - `CreateNewPort` returns a new `CGrafPort` in guest memory, initialised as Table 4-3 says, with `portRect` and visRgn the main screen's bounds and a pixel map with no pixels: a NULL base address, the main device's format, and bounds equal to portRect. Drawing into it draws nothing. It doesn't change the current port.
  - `DisposePort` disposes of it and everything it owns, and forgets it if it was current.
- **`LockPortBits(port)` / `UnlockPortBits(port)`** return `noErr`. For a window port (Phase 3), `LockPortBits` makes sure the guest-visible back buffer is current for direct access (QA1015: without it, direct writes miss the back buffer).
- **`SyncCGContextOriginWithPort(ctx, port)`** sets the context's transform so that its origin is the port's portRect top-left, flipped (y up), as `QDBeginCGContext` already sets it, and returns `noErr`.
- **How this fits the existing code.**
  - The region calls already provided (`NewRgn` … `GetRegionBounds`, `SetClip`/`GetClip`, `Get`/`SetPortClipRegion`, `Get`/`SetPortVisibleRegion`) keep their behaviour on the new in-handle format.
  - `GlobalToLocal`/`LocalToGlobal` gain the bounds-origin rule for GWorlds (Correction 9).
  - `EraseRect`/`PaintRect` gain visRgn and portRect clipping (Correction 8).

### Phase 3: GWorlds, pixel maps, colour tables, devices, the Color and Palette Managers

**Behaviour** (86): `NewPixMap`, `CopyPixMap`, `NewPixPat`, `CopyPixPat`, `GetPixPat`, `MakeRGBPat`, `PenPixPat`, `BackPixPat`, `FillCRect`, `FillCOval`, `FillCRoundRect`, `FillCArc`, `FillCRgn`, `FillCPoly`, `GetPortBackPixPat`, `GetPortPenPixPat`, `GetPortFillPixPat`, `SetPortBackPixPat`, `SetPortPenPixPat`, `SetPortFillPixPat`, `DisposeCTable`, `CTabChanged`, `PixPatChanged`, `GetMaxDevice`, `NewGDevice`, `DisposeGDevice`, `SetDeviceAttribute`, `DeviceLoop`, `Color2Index`, `Index2Color`, `InvertColor`, `RealColor`, `GetSubTable`, `MakeITable`, `AddSearch`, `AddComp`, `DelSearch`, `DelComp`, `SetClientID`, `ProtectEntry`, `ReserveEntry`, `SetEntries`, `SaveEntries`, `RestoreEntries`, `AllowPurgePixels`, `NoPurgePixels`, `NewScreenBuffer`, `NewTempScreenBuffer`, `DisposeScreenBuffer`, `ScreenRes`, `LMGetScrHRes`, `LMGetScrVRes`, `LMGetMainDevice`, `LMGetDeviceList`, `LMGetTheGDevice`, `LMSetTheGDevice`, `LMGetQDColors`, `CreateNewPortForCGDisplayID`, `NewPalette`, `GetNewPalette`, `DisposePalette`, `ActivatePalette`, `SetPalette`, `NSetPalette`, `GetPalette`, `CopyPalette`, `PmForeColor`, `PmBackColor`, `AnimateEntry`, `AnimatePalette`, `GetEntryColor`, `SetEntryColor`, `GetEntryUsage`, `SetEntryUsage`, `CTab2Palette`, `Palette2CTab`, `Entry2Index`, `SaveFore`, `SaveBack`, `RestoreFore`, `RestoreBack`, `HasDepth`, `ResizePalette`, `SetPaletteUpdates`, `GetPaletteUpdates`, `GetGray`.
Also: `DisposePixMap`, `DisposePixPat`, `GetCTSeed`, `QDGetCGDirectDisplayID`.

- **GWorlds in full.**
  - `NewGWorld` gains depths 1, 2 and 4 (indexed, with the standard tables) and honours its flags:
    - `kNativeEndianPixMap` gives the native formats (Correction 10);
    - `noNewDevice` uses `aGDevice`, and its depth and colour table (Correction 12);
    - `pixPurge`, `useTempMem` and `keepLocal` are accepted and change nothing, except that `pixPurge` makes the pixels report purgeable.
  - Depth 0 means the main device's depth (32).
  - Depths 24 and 40 keep their current meanings.
  - Any other depth gives `cDepthErr` and sets `QDError`.
  - The GWorld port gets real `grafVars`, `bkPixPat` (white), `pnPixPat` (black) and `fillPixPat` (black) handles. Its clipRgn is (-32768,…) (Correction 13).
  - `DisposeGWorld` disposes of all of them, the device (if it made one), the colour table and the pixels.
- **`UpdateGWorld(&gw, depth, bounds, ctab, gd, flags)`** follows the algorithm in chapter 6:
  - the same depth, table and size at a new origin realigns: the bounds change, the pixels stay, and the result is 0 or `alignPix`;
  - with `clipPix`, the old image is kept, clipped at the bottom and right;
  - with `stretchPix`, it is scaled to the new size;
  - a new depth translates the pixels (`newDepth`);
  - a new table remaps them (`mapPix`);
  - new memory gives `reallocPix`;
  - without `clipPix` or `stretchPix`, the image is undefined (this implementation clears it);
  - on failure it returns `gwFlagErr` and leaves the GWorld unchanged.

  The `GWorldPtr` may change, as today. This extends the current reallocate-only code (Correction 14).
- **Pixel state.**
  - `GetPixelsState`/`SetPixelsState` keep `pixelsLocked` (0x80) and `pixelsPurgeable` (0x40).
  - `AllowPurgePixels`/`NoPurgePixels` set and clear `pixelsPurgeable`.
  - Pixels are never actually purged, so `LockPixels` is always true.
  - `GetPixBaseAddr` is never NULL for a GWorld.
- **Screen buffers.**
  - `NewScreenBuffer(globalRect, purgeable, &gd, &pm)` makes a pixel map with pixels in the main device's format and depth: the main device's colour table (none, since it is direct), bounds equal to `globalRect`, and `gd` the main device.
  - `NewTempScreenBuffer` is the same.
  - `DisposeScreenBuffer` frees the pixels and the pixel map.
- **Pixel maps and patterns.**
  - `NewPixMap` copies the current device's pixel map with a new, empty colour table handle and 72 dpi.
  - `CopyPixMap` copies every field and duplicates the colour table. The base address is shared.
  - `DisposePixMap` frees the record and its colour table, never the pixels.
  - `NewPixPat` makes `patType` 1 with a `patMap` from `NewPixMap`, empty `patData`/`patXData`/`patXMap` handles, and `pat1Data` = `GetQDGlobalsGray`.
  - `CopyPixPat` copies every part.
  - `DisposePixPat` frees them. A port that still uses the pattern keeps drawing with it (Lion), so it gets a copy first.
  - `PenPixPat` and `BackPixPat` put the program's handle in the port, and later changes to the pattern show; `SetPortPenPixPat`, `SetPortBackPixPat` and `SetPortFillPixPat` copy it (Lion).
  - `GetPixPat(id)` reads `'ppat'` resource `id`, laid out as Listing A-1 and the `'ppat'` resource format in chapter 4, big-endian, into native structures. It returns NULL when the resource is missing.
  - `MakeRGBPat(pp, rgb)` makes `patType` 2 with `patMap` bounds (0,0,8,8) and `rowBytes` 2, storing the colour in the pattern's colour table.
  - `PixPatChanged` sets `patXValid` to -1 and drops any cached expansion.
  - `PenPixPat`, `BackPixPat`, `SetPortPenPixPat`, `SetPortBackPixPat` and `SetPortFillPixPat` store the handle in the port, which doesn't own it. `GetPort*PixPat(port, h)` copies the port's pattern into `h` with `CopyPixPat` and returns `h`.
  - The `FillC*` calls fill with a pixel pattern in `patCopy`.
- **Colour tables.**
  - `GetCTable(id)` returns a new copy of a standard table, or of a `'clut'` resource, or NULL (Correction 15).
  - Standard tables have `ctSeed` = id and `ctFlags` 0.
  - `DisposeCTable` frees the table.
  - `GetCTSeed` returns a new seed each call, starting above 1024, so it never collides with the standard IDs.
  - `CTabChanged(ct)` stores `GetCTSeed()` in `ctSeed`.
- **The Color Manager** works on the current device's colour table. A direct device (the main device, 16- and 32-bit GWorld devices) has no table: there `Color2Index` returns the pixel value, `Index2Color` converts it back, and `SetEntries`, `ProtectEntry`, `ReserveEntry`, `SaveEntries`, `RestoreEntries`, `MakeITable` and `GetSubTable` with a NULL target set `QDError` to `cDevErr` (-155) and do nothing. On an indexed device:
  - **Matching.** `Color2Index(rgb)` asks each search procedure (`AddSearch` chain, most recently added first) until one returns true. Otherwise it returns the non-reserved entry nearest by squared 16-bit RGB distance, with ties going to the lowest index.
  - **Lookup.** `Index2Color(i)` returns entry i.
  - **Complement.** `InvertColor(&rgb)` asks the complement procedures (`AddComp`), else takes the one's complement of each component.
  - **`RealColor(rgb)`** is true when an entry matches rgb in the top `gdResPref` bits of each component (default 4).
  - **`GetSubTable(colors, res, target)`** stores in each `value` of `colors` the index of the best match in `target`, or in the device table when `target` is NULL.
  - **`MakeITable(ctab, itab, res)`** sizes `itab` to 6 + 2^(3·res) bytes and fills it: `iTabSeed` = `ctSeed`, `iTabRes` = res, and each cell, indexed by the top `res` bits of red, green and blue in that order, holds the nearest entry to the cell's centre. A `res` outside 3–5 gives `cResErr`.
  - **`DelSearch`/`DelComp`** remove procedures.
  - **`SetClientID`** sets `gdID`.
  - **`ProtectEntry(i, flag)`** and **`ReserveEntry(i, flag)`** set and clear the protect bit (0x8000) and reserve bit (0x4000) of entry i's `value`. Reserving also copies the low byte of `gdID` into the value's low byte. A protected entry can't be changed by `SetEntries` (`cProtectErr`).
  - **`SetEntries(start, count, specs)`** replaces count + 1 entries from `start`, or by each spec's `value` when `start` is -1. It also changes `ctSeed`.
  - **`SaveEntries(src, result, list)`** copies the listed entries into `result`, and **`RestoreEntries(src, dst, list)`** copies them back without changing the seed. An index out of range becomes `colReqErr` in the list.
- **Devices.**
  - `GetMaxDevice` returns the main device for any rectangle.
  - `NewGDevice(refNum, mode)` allocates a device with all flags clear, `gdType` `clutType` and `gdRefNum` = refNum. Mode 128 or -1 is black and white; any other mode sets `gdDevType`. It gets an empty pixel map and an empty inverse table, and is not put in the device list.
  - `DisposeGDevice` frees it.
  - `SetDeviceAttribute(gd, bit, value)` sets the `gdFlags` bit. `TestDeviceAttribute` keeps reading the main device's fixed answers and reads `gdFlags` for others.
  - `DeviceLoop(rgn, proc, data, flags)` calls `proc(depth, deviceFlags, gd, data)` once, with the main device, its depth 32 and its `gdFlags`, when `rgn` (in the current port's local coordinates) intersects the main screen.
  - `ScreenRes` and `LMGetScrHRes`/`LMGetScrVRes` give 72 dpi.
  - `LMGetMainDevice` and `LMGetDeviceList` give the main device. `LMGetTheGDevice`/`LMSetTheGDevice` are `GetGDevice`/`SetGDevice`.
  - `QDGetCGDirectDisplayID(gd)` returns `CGMainDisplayID()` for the main device and 0 for others.
  - The main device itself gains a full pixel map and `gdType` 2 (Correction 16).
- **`CreateNewPortForCGDisplayID(id)`** returns NULL for any ID other than the main display. For the main display it returns a port like `CreateNewPort`'s, but whose pixel map has its own pixels: the display's size, `k32BGRAPixelFormat` in guest memory, bounds at (0,0). While the display is captured (`CGDisplayCapture`, `cgdisplay.m`), `QDFlushPortBuffer` presents those pixels the way the captured display's output is shown. Otherwise they stay offscreen.
- **Window ports get guest-visible pixels.** A window port keeps its opaque handle, but its back buffer moves into guest memory. The window's `CGBitmapContext` is created over that memory, in the same BGRA layout.
  - `GetPortPixMap(windowPort)` returns a `PixMapHandle` describing it: `k32BGRAPixelFormat`, bounds = portRect (0,0,height,width) moved by any `SetOrigin`, and rowBytes the context's.
  - `GetPixBaseAddr` gives the buffer.
  - Direct writes show after `QDFlushPortBuffer`, as drawing does today.
  - Resizing reallocates the buffer and updates the pixel map in place, so the handle stays valid.

  This replaces the host-memory backing in `carbon_windows.m`, because QuickDraw apps write window pixels directly (TQA1015) and that memory has to be reachable from the guest.
- **The Palette Manager.** Palettes are handles laid out as `Palette`. Every device is direct or offscreen, so palettes never change a device's colours; they record colours that `PmForeColor`/`PmBackColor` use.
  - **Creating and copying.**
    - `NewPalette(n, ctab, usage, tolerance)` makes n entries, the first min(n, ctSize + 1) from ctab and the rest black. Every entry gets `usage` and `tolerance`.
    - `GetNewPalette(id)` reads `'pltt'` resource id: a big-endian count and 16-byte `ColorInfo`s.
    - `DisposePalette` frees it.
    - `CopyPalette(src, dst, srcEntry, dstEntry, length)` copies entries, growing `dst` if needed, and does nothing when either handle is NULL.
    - `ResizePalette(p, n)` truncates or appends `pmCourteous` black entries.
  - **Entries.** `GetEntryColor`/`SetEntryColor` and `GetEntryUsage`/`SetEntryUsage` read and write entries.
  - **Converting.** `CTab2Palette(ctab, p, usage, tolerance)` resizes `p` to the table and copies it. `Palette2CTab(p, ctab)` resizes `ctab` to the palette and copies the colours, with `value` = index.
  - **Windows.** `SetPalette`/`NSetPalette(window, p, updates)` attach a palette to a window (or a GWorld port) and store the update mode. `GetPalette(window)` returns it, or NULL. `GetPalette((WindowRef)-1)` returns the application palette: the one `SetPalette((WindowRef)-1, …)` set, else the application's `'pltt'` resource 0, else white and black. Windows without a palette of their own use it. `ActivatePalette` changes nothing visible.
  - **Drawing colours.** `PmForeColor(i)`/`PmBackColor(i)` set the current port's foreground or background colour to entry i of the current port's palette, or of the application palette. With no palette they use black and white.
  - **Saving colours.** `SaveFore`/`SaveBack` store the current RGB colour in a `ColorSpec` with `value` 0. `RestoreFore`/`RestoreBack` set it back.
  - **`Entry2Index(i)`** returns `Color2Index` of entry i on the current device.
  - **Animation.** `AnimateEntry(window, i, rgb)` and `AnimatePalette(window, ctab, srcIndex, dstEntry, length)` change the palette's entries. No device indexes are reserved for animation, so nothing on screen changes ("no animation occurs").
  - **`GetGray(device, background, &foreground)`** returns true and stores the colour halfway between the two, component by component.
  - **`HasDepth(gd, depth, …)`** returns `depth` when it is the device's depth and 0 otherwise.
  - **`SetPaletteUpdates`/`GetPaletteUpdates`** keep the update mode, `pmAllUpdates` at first.

### Phase 4: pictures

**Behaviour** (22): `OpenPicture`, `OpenCPicture`, `ClosePicture`, `PicComment`, `GetPicture`, `QDGetPictureBounds`, `SwapPortPicSaveHandle`, `IsPortPictureBeingDefined`, `GetPictInfo`, `GetPixMapInfo`, `NewPictInfo`, `RecordPictInfo`, `RecordPixMapInfo`, `RetrievePictInfo`, `DisposePictInfo`, `QDPictCreateWithProvider`, `QDPictCreateWithURL`, `QDPictRetain`, `QDPictRelease`, `QDPictGetBounds`, `QDPictGetResolution`, `QDPictDrawToCGContext`.
Also, trivial: `NewInitPickMethodUPP`, `NewRecordColorsUPP`, `NewCalcColorTableUPP`, `NewDisposeColorPickMethodUPP`, `DisposeInitPickMethodUPP`, `DisposeRecordColorsUPP`, `DisposeCalcColorTableUPP`, `DisposeDisposeColorPickMethodUPP`, `InvokeInitPickMethodUPP`, `InvokeRecordColorsUPP`, `InvokeCalcColorTableUPP`, `InvokeDisposeColorPickMethodUPP`.

- **Recording.**
  - `OpenPicture(frame)` and `OpenCPicture(params)` return a new picture handle, hide the pen and record every drawing call made in the current port into the handle (`picSave` non-NULL) until `ClosePicture`. Recording ignores the pen's visibility.
  - Both make version 2 pictures, since every port is a colour port. `OpenCPicture` makes the extended form.
  - Calls are recorded through `putPicProc` (`StdPutPic` appends to the handle). Nesting is not allowed: a second open is ignored and returns NULL.
  - `CopyMask`, `CopyDeepMask`, `SeedFill`, `CalcMask`, `SeedCFill` and `CalcCMask` are not recorded.
  - Lines collected into an open polygon or region are not recorded either. The polygon or region is recorded when it is drawn.
  - The bytes are those of Appendix A:
    - **Header.** `picSize` = the low 16 bits of the total size; `picFrame`; `0011 02FF`; `0C00`.
      - For `OpenCPicture`: `FFFE 0000`, hRes, vRes, srcRect, then a reserved long. `picFrame` is srcRect scaled to 72 dpi with its top-left moved to (0,0).
      - For `OpenPicture`: `FFFF FFFF`, then the frame as four `Fixed` (left, top, right, bottom), then a reserved long. `picFrame` is the frame given.
    - **First opcode.** `001E` (DefHilite) follows the header.
    - **State.** Before each drawing opcode, state opcodes are written for anything it uses that differs from the state already recorded:
      - Clip (`0001` with the clip region, the first time and whenever it changes);
      - pen size, pen mode, pen pattern (`0009` for bit patterns, `0013` for pixel patterns);
      - fill pattern (`000A`/`0014`), background pattern (`0002`/`0012`);
      - colours (`001A`/`001B` RGB), op colour (`001F`), highlight (`001D`/`001C`);
      - oval size (`000B`), origin (`000C`);
      - text font/face/mode/size/extra (`0003`–`0006`, `000D`, `0016`).

      The recorded state starts at the port defaults, with one exception: the pen mode starts unknown, so it is written before the first opcode that uses it. Fill opcodes use the fill pattern and `patCopy`, not the pen mode.
    - **Drawing opcodes.** `0020`–`0023` for lines; `0030`–`0034` frame/paint/erase/invert/fill for rectangles, `0040`–`0044` for rounded rectangles, `0050`–`0054` for ovals, `0060`–`0064` for arcs (with angles), `0070`–`0074` for polygons and `0080`–`0084` for regions.
      - When the rectangle equals the last rectangle recorded, the "Same" forms are used instead: `0038`–`003C`, `0048`–`004C`, `0058`–`005C`, `0068`–`006C` with angles only.
      - Polygons are written as their record, big-endian.
      - Text uses `0028`–`002B`.
      - `CopyBits` uses `0090`/`0091`/`0098`/`0099` for indexed sources and `009A`/`009B` for direct ones. Rows are packed with `PackBits` when `rowBytes` ≥ 8, with a byte count when `rowBytes` ≤ 250 and a word count above that. Direct pixels are written 32-bit, packType 4: component planes, packed.
      - `PicComment(kind, size, h)` writes `00A0 kind` when `size` is 0 and `h` NULL, else `00A1 kind size data`.
      - Regions are written as 10-byte rectangles when rectangular. A non-rectangular region (clip or shape) is written in this implementation's band format, big-endian. A decision: Apple's format is not documented.
    - **End.** `00FF`, after padding to an even length. Opcodes are word-aligned, with a 0 byte after odd-sized data.
  - With these rules, `tests/guest/quickdraw_picture.c` reproduces Listings A-5 and A-6 byte for byte.
- **Playing.**
  - **Scaling and clipping.** `DrawPicture(pic, dstRect)` replays the opcodes through the current port's bottlenecks, scaled so that `picFrame` (or, for extended pictures, srcRect) maps onto `dstRect` with `MapRect`/`MapPt`/`MapRgn`. It saves and restores the port's pen, colours, patterns, text state and clip region. The picture's clip opcodes intersect the port's clip.
  - **What it draws.** It draws only what the picture draws: pixels it doesn't touch keep their colour (Correction 17). Version 1 pictures are read byte-wise, as `qt_pict.c` does.
  - **Unknown and special opcodes.** Unknown opcodes are skipped by the sizes in Table A-2, as `qt_pict.c` does. For version 2 pictures they go to `opcodeProc` first (`StdOpcode` skips them). Comments go to `commentProc` (`StdComment` ignores them). Opcode `8200` (compressed QuickTime image) keeps using the QuickTime decoder.
  - **Fonts.** `fontName` (`002C`) maps the font by name through the font table in `fonts.c`.
  - **Region data.** Region data in a picture that is not in this implementation's format is used as its bounding box.
  - **Errors.** `noMemForPictPlaybackErr` when memory runs out.
- **Other calls.**
  - `GetPicture(id)` is `GetResource('PICT', id)`.
  - `QDGetPictureBounds(pic, &r)` returns `picFrame` byte-swapped, and its argument.
  - `SwapPortPicSaveHandle` swaps `picSave`; NULL pauses recording. `IsPortPictureBeingDefined` is `picSave != NULL`.
- **Picture Utilities** (chapter 7).
  - `GetPictInfo(pic, &info, verb, colors, method, version)` fills a `PictInfo` by reading the picture:
    - counts of text, line, rect, round rect, oval, arc, poly, region, bitmap, pixmap and comment opcodes (the "Same" forms count too);
    - `hRes`/`vRes` and `sourceRect` from the header (72 dpi and `picFrame` for version 2);
    - `depth`, the deepest pixel data or 1;
    - `uniqueColors`.
  - `returnColorTable`/`returnPalette` make a table or palette of the `colors` most frequent colours (`popularMethod`; `systemMethod` means popular; `medianMethod` picks the colours spread across the used range).
  - `recordComments` makes `commentHandle` (an array of `CommentSpec`: count, ID). `recordFontInfo` makes `fontHandle` and `fontNamesHandle`.
  - A custom method ID above 127 gives `pictInfoIDErr` (-11001) in this implementation, because `'cpmt'` code resources can't run.
  - `GetPixMapInfo` does the same for a pixel map.
  - `NewPictInfo`, `RecordPictInfo`, `RecordPixMapInfo`, `RetrievePictInfo` and `DisposePictInfo` accumulate the same over several pictures and pixel maps under an opaque ID.
- **QDPictToCGContext.**
  - **Creating.** `QDPictCreateWithProvider(provider)` and `QDPictCreateWithURL(url)` read the data and look for a picture at byte 0 or byte 512. They return NULL when neither holds one, or when the frame is empty.
  - **Retain count.** The reference starts at 1. `QDPictRetain` increments it and returns its argument. `QDPictRelease` decrements it and frees it at 0.
  - **Bounds and resolution.** `QDPictGetBounds` returns (0, 0, width, height) of `picFrame` in 1/72-inch units, which `picFrame` already uses. `QDPictGetResolution` returns hRes/vRes as floats (72 for version 1 and 2 pictures).
  - **`QDPictDrawToCGContext(ctx, rect, pict)`** plays the picture into a 32-bit offscreen port the size of `rect` in device pixels, then composites the pixels it drew into `rect`. Untouched pixels stay transparent. It returns `noErr`, or `paramErr` for NULL arguments.
- **How this fits the existing code.** `qt_pict.c`'s decoder becomes the playback engine's bitmap path. `KillPicture` stays `DisposeHandle`. `GetMoviePict`, `GetTrackPict` and the graphics importers keep producing and reading the same pictures.

### Phase 5: bottlenecks, cursors and colour cursors

**Behaviour** (34): `SetStdProcs`, `SetStdCProcs`, `StdRect`, `StdRRect`, `StdOval`, `StdArc`, `StdPoly`, `StdRgn`, `StdBits`, `StdLine`, `StdComment`, `StdGetPic`, `StdPutPic`, `StdOpcode`, `GetPortGrafProcs`, `SetPortGrafProcs`, `GetPortCustomXFerProc`, `SetPortCustomXFerProc`, `GetCCursor`, `SetCCursor`, `DisposeCCursor`, `GetQDGlobalsArrow`, `SetQDGlobalsArrow`, `QDIsNamedPixMapCursorRegistered`, `QDUnregisterNamedPixMapCursur`, `QDGetCursorNameForSystemCursor`, `QDSetCursorScale`, `QDGetCursorScale`, `QDGetCursorData`, `GetPattern`, `GetIndPattern`, `GetMaskTable`, `QDSwapTextFlags`, `QDSwapPortTextFlags`.
Also: `ShieldCursor`.

- **Bottlenecks.**
  - **Where calls go.** Every drawing call in a port reaches the port's `grafProcs` record when it is non-NULL, and the standard routine otherwise. A `GrafPort`'s record is a `QDProcs`, a `CGrafPort`'s a `CQDProcs`:
    - shapes go to the shape's proc with a verb;
    - lines to `lineProc(newPt)`;
    - text to `textProc` and `txMeasProc` (`StdText`/`StdTxMeas`, `text-drawing.md`);
    - `CopyBits` into the current port to `bitsProc`;
    - comments to `commentProc`;
    - picture bytes to `putPicProc` while recording and from `getPicProc` while playing;
    - unknown version 2 opcodes to `opcodeProc`.
  - **Calling guest code.** The bridge calls guest procs through `cpu_call` with the i386 calling convention. Pascal-declared procs on Mac OS X use the C convention.
  - **The standard routines.** `SetStdProcs`/`SetStdCProcs` fill a record with the addresses of the standard routines; the `CQDProcs` fields after `opcodeProc` are 0. The `Std*` routines are what the high-level calls do. Calling them directly from a custom proc draws, and records when a picture is open.
  - **Accessors.** `GetPortGrafProcs`/`SetPortGrafProcs` read and write `grafProcs`. The record is the guest's, never copied.
- **Custom transfer.**
  - `SetPortCustomXFerProc(port, proc, flags, refCon)` installs a custom transfer procedure, and `GetPortCustomXFerProc` returns it with `noErr` (NULL when none).
  - While one is installed, every drawing operation in the port calls it once per horizontal run of destination pixels. The call gets a `CustomXFerRec` with version 0, pointers to the run's source pixels (the colour drawn, 32-bit ARGB), its destination pixels, a result buffer, the refCon, `pixelSize` 32, `pixelCount`, `firstPixelHV` and `destBounds`. The result buffer starts as the normal result. Its contents replace the destination after the call.
- **Cursors.**
  - **The arrow.** `GetQDGlobalsArrow` returns the standard arrow: the classic 16×16 arrow image with its hotspot (1,1), a decision. `SetQDGlobalsArrow` replaces it, so later `InitCursor` and `SetCursor(&arrow)` show the new image.
  - **Colour cursors.** `GetCCursor(id)` reads `'crsr'` resource id into a `CCrsr` with its `PixMap` and data handles, big-endian converted, or returns NULL. `SetCCursor(ccrsr)` shows it through `NSCursor` from `crsrMap`/`crsrData` (with `crsrMask` and `crsr1Data` as in chapter 8), or does nothing when headless. `DisposeCCursor` frees what `GetCCursor` made.
  - **Named cursors.** `QDIsNamedPixMapCursorRegistered(name)` reports whether `QDRegisterNamedPixMapCursor` registered the name. `QDUnregisterNamedPixMapCursur` (the header's misspelling) is `QDUnregisterNamedPixMapCursor`.
  - **System cursor names.** `QDGetCursorNameForSystemCursor(id)` returns a constant C string for each `QDXSystemCursorID` below `kQDXNumberOfSystemCursors`, a decision: `"com.apple.qd.arrow"` and similar names after the enum. Other IDs give NULL.
  - **Scale.** `QDSetCursorScale(s)` keeps `s` for `QDGetCursorScale` when it is at least 0.5, else returns `paramErr`. The host cursor isn't scaled.
  - **`QDGetCursorData(context, &pm, &hot)`** returns a new 32-bit ARGB `PixMap` (pixels from `NewPtr`, mask in alpha) with the current cursor's image, which is the arrow when the image is not known. It also returns the hotspot.
  - **`ShieldCursor(rect, offset)`** hides the cursor as `HideCursor` does when the rectangle, moved by `offset` into global coordinates, contains the pointer. It is balanced by `ShowCursor`.
- **Pattern resources.** `GetPattern(id)` reads `'PAT '` id into a new `PatHandle`, or NULL. `GetIndPattern(&pat, listID, index)` reads entry `index` (from 1) of `'PAT#'` listID, or leaves `pat` unchanged when it is missing. The system pattern list (`sysPatListID` 0) is not provided.
- **`GetMaskTable`** returns a pointer to a 48-byte table of three groups of 16 masks, a decision since the table is not documented. The groups are left masks `0x0000, 0x8000, 0xC000 … 0xFFFE`, right masks `0xFFFF, 0x7FFF … 0x0001` and bit masks `0x8000 … 0x0001`, as words in native order.
- **`QDSwapTextFlags(flags)`/`QDSwapPortTextFlags(port, flags)`** store the text flags (global, or per port with NULL meaning the current port) and return the previous value. `kQDUseTrueTypeScalerGlyphs`, `kQDUseCGTextRendering` and `kQDUseCGTextMetrics` are recorded. Text always draws through CoreText, so the flags change nothing else. `SwapQDTextFlags` in `text-drawing.md` is the same call.
- **How this fits the existing code.** `SetCursor`, `GetCursor`, `InitCursor`, `HideCursor`/`ShowCursor`/`ObscureCursor`, the theme cursors and the named pixmap cursors in `carbon_windows.m` keep their behaviour. `ShieldCursor` joins their hide count.

### Phase 6: the rest of QuickDraw Text and the Font Manager

This phase is specified in [`text-drawing.md`, "Phase 2"](text-drawing.md#phase-2-the-rest-of-quickdraw-text-and-the-font-manager). It covers:

- the 15 missing functions of `QuickdrawText.h` and the 35 of `Fonts.h`;
- the host-exported `StyleRunDirection` UPPs and four Font Manager calls;
- the ten Font Manager low-memory accessors in `QuickdrawAPI.h`: `LMGetLastFOND`, `LMSetLastFOND`, `LMGetWidthListHand`, `LMSetWidthListHand`, `LMGetWidthPtr`, `LMSetWidthPtr`, `LMGetWidthTabHandle`, `LMSetWidthTabHandle`, `LMGetLastSPExtra` and `LMSetLastSPExtra`.

Its classes are 44 behaviour, 2 documented failures and 21 trivial over 67 functions, which include those ten and seven host-exported ones. Its tests are `tests/guest/qd_text_measure.c`, `qd_text_trunc.c` and `font_manager_iter.c`.

## Documented failures

These calls cannot do anything meaningful on a modern Mac. Each returns exactly what the table says and changes nothing else.

| Function | Phase | Result |
|---|---|---|
| `SetDepth(gd, depth, whichFlags, flags)` | 3 | The host's screen depth can't be changed: returns `noErr` when `depth` is the device's depth, else `cDepthErr` (-157). |
| `RestoreDeviceClut(gd)` | 3 | No device has a colour lookup table: does nothing. |
| `InitPalettes()` | 3 | Nothing to initialise: does nothing. |
| `InitGDevice(refNum, mode, gd)` | 3 | No device has a driver ("InitGDevice does nothing" for devices without one): does nothing. |
| `OpenCursorComponent(c, &ci)` | 5 | No cursor components exist: stores NULL and returns `invalidComponentID` (-3000). |
| `CloseCursorComponent(ci)`, `SetCursorComponent(ci)`, `CursorComponentChanged(ci)`, `CursorComponentSetData(ci, data)` | 5 | `paramErr` (-50). |
| `CWMatchPixMap(cw, pm, proc, refCon)` | 3 | No colour matching: returns `noErr` and leaves the pixels unchanged, as an identity match would. Since [colorsync.md](colorsync.md) Phase 2 this holds only for a NULL colour world; a real one matches the pixels. |
| `CWCheckPixMap(cw, pm, proc, refCon, result)` | 3 | Returns `noErr` and clears `result`'s bits: every colour is in gamut. Since [colorsync.md](colorsync.md) Phase 2 this holds only for a NULL colour world; a real one checks the pixels. |
| `NCMBeginMatching(src, dst, &ref)` | 4 | Returns `noErr` with a non-NULL opaque reference. Drawing is not matched while it is active. |
| `CMEndMatching(ref)` | 4 | Disposes of the reference. |
| `CMEnableMatchingComment(enable)` | 4 | Does nothing. |
| `NCMUseProfileComment(prof, flags)` | 4 | Records nothing and returns `noErr`. |
| `NCMDrawMatchedPicture(pic, dst, rect)` | 4 | `DrawPicture(pic, rect)` without matching. |

That is 16 functions.

## Trivial

One line each. Phase in brackets.

| Function | Behaviour |
|---|---|
| `GrafDevice(device)` [1] | Stores `device` in the current port's `device` field. Nothing reads it. |
| `ColorBit(bit)` [1] | Stores `bit` in `colrBit`. Only printing uses it, so drawing is unchanged. |
| `QDDone(port)` [1] | Returns true: drawing is synchronous. |
| `LMSetQDColors(h)` [3] | Replaces the handle `LMGetQDColors` returns. `ForeColor` keeps using Table 4-4. |
| `LMSetMainDevice(gd)`, `LMSetDeviceList(gd)` [3] | Ignored: the device list is fixed. |
| `LMSetScrHRes(v)`, `LMSetScrVRes(v)` [3] | Stored, and returned by the getters and `ScreenRes`. |
| `LMGetCursorNew()`, `LMSetCursorNew(b)` [5] | Get and set a flag, false at first. Nothing else reads it. |
| `AllocCursor()` [5] | Does nothing: cursor memory is the host's. |
| `QDDisplayWaitCursor(force)` [5] | Does nothing: the host shows the busy cursor. |
| `PortChanged(port)` [3] | Drops cached expansions of the port's patterns. |
| `GDeviceChanged(gd)` [3] | Drops the device's cached inverse table. |
| `OffscreenVersion()` [3] | Returns 0x00000130. |
| `PMgrVersion()` [3] | Returns 0x0202, System 7's Palette Manager. |
| `NewRegionToRectsUPP`, `DisposeRegionToRectsUPP`, `InvokeRegionToRectsUPP` [2] | A UPP is the procedure pointer; `Invoke` calls it. Host-exported, reimplemented with `QDRegionToRects`. |
| `NewInitPickMethodUPP`, `NewRecordColorsUPP`, `NewCalcColorTableUPP`, `NewDisposeColorPickMethodUPP`, `DisposeInitPickMethodUPP`, `DisposeRecordColorsUPP`, `DisposeCalcColorTableUPP`, `DisposeDisposeColorPickMethodUPP`, `InvokeInitPickMethodUPP`, `InvokeRecordColorsUPP`, `InvokeCalcColorTableUPP`, `InvokeDisposeColorPickMethodUPP` [4] | The same rule; `Invoke` calls the guest procedure with `cpu_call`. Host-exported. |
| `NewQD*UPP`, `DisposeQD*UPP`, `InvokeQD*UPP`, `NewDeviceLoopDrawingUPP` and the colour search/complement UPPs (`QuickdrawTypes.h`) [5] | The same rule. They are not on the tier-2 list but the tests use them. |

The trivial functions on the tier-2 missing list are: `GrafDevice`, `ColorBit`, `QDDone`, `LMSetQDColors`, `LMSetMainDevice`, `LMSetDeviceList`, `LMSetScrHRes`, `LMSetScrVRes`, `LMGetCursorNew`, `LMSetCursorNew`, `AllocCursor`, `QDDisplayWaitCursor`, `PortChanged`, `GDeviceChanged`, `OffscreenVersion`, `PMgrVersion`. That is 16.

## Counts

From the tier-2 list (`missing` per header) and the phase lists above; a script checked that every missing function is in exactly one class.

| Header | Missing | Behaviour | Documented failure | Trivial | In `text-drawing.md` |
|---|---|---|---|---|---|
| `QuickdrawAPI.h` | 244 | 210 | 13 | 11 | 10 |
| `QDOffscreen.h` | 11 | 7 | 0 | 4 |  |
| `Palettes.h` | 32 | 28 | 3 | 1 |  |
| `PictUtils.h` | 7 | 7 | 0 | 0 |  |
| `QDPictToCGContext.h` | 7 | 7 | 0 | 0 |  |
| `QuickdrawText.h` | 15 | | | | 15 |
| `Fonts.h` | 35 | | | | 35 |

This document classifies 291 of the 351 missing functions: 259 behaviour, 16 documented failures and 16 trivial. Phase 1 has 73, Phase 2 44, Phase 3 86, Phase 4 22 and Phase 5 34 of the behaviour functions. The other 60 (all of `QuickdrawText.h` and `Fonts.h`, and the ten Font Manager low-memory accessors of `QuickdrawAPI.h`) are Phase 6, classified in `text-drawing.md`.

**Host-exported functions.** The tier-2 list marks 45 functions in these headers as still exported by the host. The host versions work on host memory with 64-bit pointers, so they can't take the guest's regions, pixel maps, ports or procedure pointers, and the generator skips them (their headers have hand-written bridges). All are reimplemented:

| Function | Header | Phase | Class |
|---|---|---|---|
| `AddPt` | `QuickdrawAPI.h` | 1 | behaviour |
| `AngleFromSlope` | `QuickdrawAPI.h` | 1 | behaviour |
| `BitMapToRegion` | `QuickdrawAPI.h` | 2 | behaviour |
| `ClipCGContextToRegion` | `QuickdrawAPI.h` | 2 | behaviour |
| `DisposePixMap` | `QuickdrawAPI.h` | 3 | behaviour |
| `DisposePixPat` | `QuickdrawAPI.h` | 3 | behaviour |
| `EqualPt` | `QuickdrawAPI.h` | 1 | behaviour |
| `GetCTSeed` | `QuickdrawAPI.h` | 3 | behaviour |
| `HandleToRgn` | `QuickdrawAPI.h` | 2 | behaviour |
| `IsValidRgnHandle` | `QuickdrawAPI.h` | 2 | behaviour |
| `MapPt` | `QuickdrawAPI.h` | 1 | behaviour |
| `MapRect` | `QuickdrawAPI.h` | 1 | behaviour |
| `MapRgn` | `QuickdrawAPI.h` | 2 | behaviour |
| `Pt2Rect` | `QuickdrawAPI.h` | 1 | behaviour |
| `PtToAngle` | `QuickdrawAPI.h` | 1 | behaviour |
| `QDGetCGDirectDisplayID` | `QuickdrawAPI.h` | 3 | behaviour |
| `QDRegionToRects` | `QuickdrawAPI.h` | 2 | behaviour |
| `RgnToHandle` | `QuickdrawAPI.h` | 2 | behaviour |
| `ScalePt` | `QuickdrawAPI.h` | 1 | behaviour |
| `SetPt` | `QuickdrawAPI.h` | 1 | behaviour |
| `ShieldCursor` | `QuickdrawAPI.h` | 5 | behaviour |
| `SlopeFromAngle` | `QuickdrawAPI.h` | 1 | behaviour |
| `SubPt` | `QuickdrawAPI.h` | 1 | behaviour |
| `DisposeCalcColorTableUPP` | `PictUtils.h` | 4 | trivial |
| `DisposeDisposeColorPickMethodUPP` | `PictUtils.h` | 4 | trivial |
| `DisposeInitPickMethodUPP` | `PictUtils.h` | 4 | trivial |
| `DisposeRecordColorsUPP` | `PictUtils.h` | 4 | trivial |
| `DisposeRegionToRectsUPP` | `QuickdrawAPI.h` | 2 | trivial |
| `InvokeCalcColorTableUPP` | `PictUtils.h` | 4 | trivial |
| `InvokeDisposeColorPickMethodUPP` | `PictUtils.h` | 4 | trivial |
| `InvokeInitPickMethodUPP` | `PictUtils.h` | 4 | trivial |
| `InvokeRecordColorsUPP` | `PictUtils.h` | 4 | trivial |
| `InvokeRegionToRectsUPP` | `QuickdrawAPI.h` | 2 | trivial |
| `NewCalcColorTableUPP` | `PictUtils.h` | 4 | trivial |
| `NewDisposeColorPickMethodUPP` | `PictUtils.h` | 4 | trivial |
| `NewInitPickMethodUPP` | `PictUtils.h` | 4 | trivial |
| `NewRecordColorsUPP` | `PictUtils.h` | 4 | trivial |
| `NewRegionToRectsUPP` | `QuickdrawAPI.h` | 2 | trivial |
| `DisposeStyleRunDirectionUPP` | `QuickdrawText.h` | 6 | in `text-drawing.md` |
| `FMGetATSFontFamilyRefFromFontFamily` | `Fonts.h` | 6 | in `text-drawing.md` |
| `FMGetFontFamilyFromATSFontFamilyRef` | `Fonts.h` | 6 | in `text-drawing.md` |
| `InvokeStyleRunDirectionUPP` | `QuickdrawText.h` | 6 | in `text-drawing.md` |
| `IsAntiAliasedTextEnabled` | `Fonts.h` | 6 | in `text-drawing.md` |
| `NewStyleRunDirectionUPP` | `QuickdrawText.h` | 6 | in `text-drawing.md` |
| `SetAntiAliasedTextEnabled` | `Fonts.h` | 6 | in `text-drawing.md` |

That is 23 behaviour, 15 trivial and 7 classified in `text-drawing.md`.

## Corrections

Already provided functions whose current behaviour contradicts the documentation. Each has test lines that fail today.

1. **`ForeColor`/`BackColor`** set only white and black. They must use the `QDColors` values of Table 4-4. Test: `quickdraw_modes` "ForeColor red…" to "BackColor blue".
2. **`PaintRect`** ignores the pen pattern and the pen mode, and **`EraseRect`** ignores the background pattern. They must follow Table 3-1/Table 4-1. Tests: `quickdraw_modes` pattern-mode rows; `quickdraw_shapes` "patterns" rows 0–1.
3. **`LineTo`/`Line`** draw when `pnMode` is a source mode. `PenMode` says no drawing is performed. They must also honour `HidePen`. Test: `quickdraw_pen` rows 8 and 9.
4. **`GetPenState`** always returns a black pattern, and **`SetPenState`** ignores the pattern. They must carry the pen pattern. Test: `quickdraw_pen` "set" and "port setters" lines.
5. **`CopyBits`** copies for every mode except `transparent`. It must apply the source modes with colorizing, the arithmetic modes and `hilite`. Tests: `quickdraw_modes` source-mode, "colorized" and arithmetic lines, "CopyBits hilite".
6. **`CopyBits`** into the current port ignores the port's clip and visible regions. Test: `quickdraw_copybits` rows 7–10 (made with `SetClip`).
7. **`CopyMask`** thresholds the mask's luminance, and **`CopyDeepMask`** blends by luminance. Both must weight each component: (1 − mask) × source + mask × destination. Test: `quickdraw_copybits` "masked 2" and "masked 3".
8. **`EraseRect`/`PaintRect`** clip to the clip region only. They must also clip to the visible region and portRect. Test: `quickdraw_regions` "clip and vis" rows and "port rect".
9. **`GlobalToLocal`/`LocalToGlobal`** ignore a GWorld's bounds origin. Test: `quickdraw_ports` "GlobalToLocal of 0,0 in b".
10. **`NewGWorld`** ignores `kNativeEndianPixMap`. Test: `quickdraw_layout` "depth 32 native", "depth 16 native".
11. **Non-rectangular regions** keep their shape outside the handle, so a `HandToHand` copy loses it. Test: `quickdraw_regions` "HandToHand copy at", "copy equal".
12. **`NewGWorld`** ignores `noNewDevice` and its `aGDevice`. Test: `quickdraw_gworld` "noNewDevice".
13. **A new GWorld's clip region** is (-32767,-32767,32767,32767). Table 4-3 says (-32768,-32768,32767,32767). Tests: `quickdraw_layout` "port clip", `quickdraw_regions` "initial clip", `quickdraw_ports` "clip top".
14. **`UpdateGWorld`** loses the image with `clipPix` and `stretchPix` and doesn't translate depth. Test: `quickdraw_gworld` "clipPix", "stretchPix", "newDepth".
15. **`GetCTable`** returns NULL for the standard IDs. Test: `quickdraw_gworld` "GetCTable".
16. **The main device** has `gdType` 0 and a pixel map without `pixelType`, `cmpCount` or `cmpSize`. It is a 32-bit direct device. Test: `quickdraw_layout` "main device".
17. **`DrawPicture`** paints a white canvas over the whole frame and doesn't play drawing opcodes. Test: `quickdraw_picture` "hand-made picture over red".

`text-drawing.md` lists four more for text (`chExtra` on spaces, `OutlineMetrics`, `FontMetrics`).

## Tests

All tests are in `tests/guest/`. Each starts with `// sdk: 10.6`, so it compiles against the 10.6 SDK headers with their real declarations and 32-bit constants. `qd_check.h` holds shared helpers: GWorld setup, pixel access and printing. Each test has a `NAME.expected.pending` file with its full expected stdout. When a test's phase lands, rename it to `NAME.expected`.

The expected outputs were written from the documentation, not from running anything. Every file cites its sources in its header comment. Pixels are read back from GWorlds through `GetPixBaseAddr`/`GetPixRowBytes`, with no window server. Results that the documentation doesn't pin are checked only by documented properties: oval, arc, round-rect and polygon edges, and scaled copies. Each test runs headless in about a second.

"Today" below is the count of lines that already match under `main` at `921ca16` (`S32_MUTE=1 S32_HEADLESS=1`, arm64 interpreter). Every test builds and runs to completion today.

| Test | Phase | Checks | Today |
|---|---|---|---|
| `quickdraw_pen.c` | 1 | Pen state, lines with 1×1 and 2×3 pens, `HidePen`/`ShowPen`, `patXor`, a source-mode pen, a 0-width pen, `SetPenState`, the port pen accessors. | 13 of 20 |
| `quickdraw_shapes.c` | 1 | `FrameRect` with pen sizes, `PaintRect`, `InvertRect`, `EraseRect`, `FillRect` with pattern alignment, `PenPat`, `BackPat`; ovals (bounding box, symmetry, frame thickness), round rects, wedges by quadrant, `EraseOval`/`InvertOval`/`FillOval`; polygons (record, painting inside the box, framing below and right, `OffsetPoly`). | 4 of 37 |
| `quickdraw_modes.c` | 1 | `ForeColor` colours, pixel and `GetCPixel`/`SetCPixel` conversions for 32 and 16 bits (Figures 4-5 to 4-8), the 8 pattern modes, the 8 source modes, colorizing, the arithmetic modes, `transparent`, `hilite` and `HiliteMode`. | 6 of 49 |
| `quickdraw_geometry.c` | 1 | Point arithmetic, `DeltaPoint`, `Pt2Rect`, `PtToAngle`, `ScalePt` (IM's own example), `MapPt`/`MapRect`, `Random`, `StuffHex`, `PackBits`/`UnpackBits` (TN1023's example). | 1 of 17 |
| `quickdraw_ports.c` | 1, 2 | `SetPort`, `QDSwapPort`, `GetGWorld`/`GetGDevice`, per-thread ports, `GlobalToLocal` with a bounds origin, `SetOrigin`, pattern origin, `PortSize`/`MovePortTo`, accessors, regions, polygons and pictures being defined, `QDError`, the QuickDraw globals, `CreateNewPort`. | 8 of 34 |
| `quickdraw_regions.c` | 2 | `OpenRgn`/`CloseRgn` (framed shapes and line loops), the region operations, `InsetRgn` on an L shape, `MapRgn`, drawing regions (`FrameRgn` = region minus inset), clip ∩ vis ∩ portRect, `BitMapToRegion`, `RgnToHandle`/`HandleToRgn`, `HandToHand` copies, `QDRegionToRects`. | 21 of 75 |
| `quickdraw_copybits.c` | 2 | `CopyBits` exact, with a mask region, clipped by the current port only, scaled up and down, 32→16 and through 8 bits; `CopyMask` with 1-bit and colour masks, `CopyDeepMask`, `ScrollRect` and its update region, `SeedFill`, `CalcMask`, `GetPixel`. | 16 of 31 |
| `quickdraw_layout.c` | 3 | Sizes and offsets of the structures; a new GWorld's `CGrafPort` fields (Table 4-3), clip and vis; field updates by `RGBForeColor`/`PenSize`; the GWorld device; the main device; `PixMap` fields for depths 32, 16, 8, 4, 2 and 1 and with `kNativeEndianPixMap`. | 17 of 24 |
| `quickdraw_gworld.c` | 3 | Pixel states, `UpdateGWorld` with `clipPix`/`stretchPix`/depth change, `noNewDevice`, `NewPixMap`/`CopyPixMap`, the Color Manager round trips, `GetSubTable`, `GetCTable`, seeds, pixel patterns (`PenPixPat`, `BackPixPat`, `FillCRect`, `MakeRGBPat`), the Palette Manager, `NewGDevice`/`SetDeviceAttribute`, `GetMaxDevice`, `DeviceLoop`. | 0 of 36 |
| `quickdraw_picture.c` | 4 | Listing A-4 recorded with `OpenCPicture` gives Listing A-5 and with `OpenPicture` Listing A-6, byte for byte; `QDGetPictureBounds`; `GetPictInfo`; recording `PicComment`; playback over a background and at twice the size; a hand-built picture over red; `QDPictCreateWithProvider` at offset 512, `QDPictGetBounds`/`QDPictGetResolution`/`QDPictDrawToCGContext`. | 0 of 26 |
| `quickdraw_procs.c` | 5 | `SetStdCProcs`/`SetStdProcs`, custom rect/line/oval/rrect/rgn/bits/comment procs and their verbs, a proc that doesn't call the standard one, custom transfer procs, the arrow global, system cursor names, cursor scale, named cursors, `GetCCursor`. | 4 of 27 (all four by fail-soft coincidence or existing calls) |
| `qd_text_measure.c`, `qd_text_trunc.c`, `font_manager_iter.c` | 6 | See `text-drawing.md`. | 0 of 23, 4 of 16, 0 of 21 |

Where the expected lines fail today, the cause is either a missing function (the runtime logs it as unimplemented and the call returns 0) or one of the [Corrections](#corrections).

## Sources

- SDK headers, `MacOSX10.6.sdk`, `ApplicationServices.framework/Frameworks/QD.framework/Headers`: `QuickdrawAPI.h`, `QuickdrawTypes.h`, `QDOffscreen.h`, `QuickdrawText.h`, `Palettes.h`, `PictUtils.h`, `QDPictToCGContext.h`, `Fonts.h`. These are Latin-1 text. Layouts were measured with clang `offsetof` for `-target i386-apple-macos10.6`.
- Apple, *Inside Macintosh: Imaging With QuickDraw* (1994), https://developer.apple.com/library/archive/documentation/mac/pdf/ImagingWithQuickDraw.pdf, read as extracted text. The chapters used:
  - 1 "Introduction to QuickDraw" (points, pixels, the pen);
  - 2 "Basic QuickDraw" (bitmaps, local and global coordinates, `ScrollRect`, `SetOrigin`, `PortSize`, `MovePortTo`, `ClipRect`, `BitMapToRegion`, `GetPixel`, Table 2-2);
  - 3 "QuickDraw Drawing" (the pen, bit patterns, Table 3-1, every shape routine, regions, polygons, `CopyBits`, `CopyMask`, `CopyDeepMask`, `SeedFill`, `CalcMask`, the eight-colour system, `QDDone`, bottlenecks);
  - 4 "Color QuickDraw" (Figures 4-5 to 4-8, Tables 4-1 to 4-6, arithmetic modes, highlighting, `CGrafPort`, pixel patterns, colour tables, `QDError` and its result codes, `PortChanged` and the other change calls);
  - 5 "Graphics Devices";
  - 6 "Offscreen Graphics Worlds";
  - 7 "Pictures" (including the Picture Utilities);
  - 8 "Cursor Utilities";
  - Appendix A "Picture Opcodes" (Tables A-2, A-3 and Listings A-1 to A-7).
- Apple, *Inside Macintosh: Advanced Color Imaging Reference*, https://developer.apple.com/library/archive/documentation/mac/ACIReference/ACIReference-11.html (chapter 1, Palette Manager Reference, pages 12–54) and chapter 5 (Color Manager Reference, pages 341–370). The table of contents is https://developer.apple.com/library/archive/documentation/mac/ACI/ACI-2.html.
- Apple, *Inside Macintosh: Text* (1993), https://developer.apple.com/library/archive/documentation/mac/pdf/Text.pdf, for Phase 6 (see `text-drawing.md`).
- Apple, *Inside Macintosh: Operating System Utilities*, `Random`: https://developer.apple.com/library/archive/documentation/mac/OSUtilities/OSUtilities-63.html.
- Apple, *Universal Binary Programming Guidelines*, "Guidelines for Specific Scenarios": GWorlds and pixel formats, `kNativeEndianPixMap`, `QDGetPictureBounds`, `DeltaPoint`. https://developer.apple.com/library/archive/documentation/MacOSX/Conceptual/universal_binary/universal_binary_tips/universal_binary_tips.html.
- Apple, Technical Note TN1023, "Understanding PackBits", https://developer.apple.com/library/archive/technotes/tn/tn1023.html.
- Apple, Technical Q&A QA1015, on drawing into a window's back buffer with `LockPortBits`. It is cited from Apple's March 2005 developer CD, as mirrored at https://discmaster.textfiles.com/ (the developer.apple.com page is gone).
- This repository's current tree at `921ca16`: the files listed under [What exists today](#what-exists-today).

Nothing Apple ships was disassembled, and no other QuickDraw implementation was consulted.

## Decisions

Choices made where the sources are silent. Add to this list when you make one.

- **The region data format** after the bounding box is little-endian bands (see [Regions](#regions)), self-contained in the handle and canonical. It replaces the host-side rectangle table.
- **Ovals** use the pixel-centre ellipse test. **Round-rect corners** are quarter ovals, clamped to the rectangle. **Wedges** use the rectangle-relative angle of each pixel centre. **Polygons** use even-odd parity of pixel centres. **Lines** step along a Bresenham line.
- **The patOr text.** `PenMode`'s comment that `patOr` "inverts" is taken as a typo for Table 3-1's "force black/apply foreground".
- **`srcXor`/`notSrcXor` on direct pixels** XOR the stored component bits with the complement of the source, or with the source itself.
- **Arithmetic precision.** Arithmetic modes work at the stored component precision (8 or 5 bits). `subPin` and `subOver` compute destination minus source.
- **`ditherCopy`** is ignored on every destination.
- **`HiliteMode` and the highlight colour.** `HiliteMode` starts at 0xFF. `LMGetHiliteRGB` starts from the host's selected-text colour, or yellow.
- **Unlisted `ForeColor` values** map by their colour-plane bits (see [Colours, patterns and transfer modes](#colours-patterns-and-transfer-modes)).
- **`GetQDGlobalsGray`** is `AA 55 AA 55 …`. **The arrow cursor** is the classic image with hotspot (1,1).
- **The 4-bit default colour table (68)**, in index order:
  - white;
  - yellow FC00 F37D 052F;
  - orange FFFF 8000 0000;
  - red DD6B 08C2 06A2;
  - magenta F2D7 0856 84EC;
  - purple 8000 0000 FFFF;
  - blue 0000 0000 D400;
  - cyan 0241 AB54 EAFF;
  - green 0000 64AF 11B0;
  - dark green 0000 8000 0000;
  - brown 8000 4000 0000;
  - tan C000 A000 8000;
  - light gray C000 C000 C000;
  - medium gray 8000 8000 8000;
  - dark gray 4000 4000 4000;
  - black.

  The eight `QDColors` are exact. The other entries are not claimed to match the system's. The 2-bit colour table (66) is white, the highlight colour, 8000 8000 8000 and black.
- **The 8-bit standard tables** stay as `qt_quickdraw.c` builds them.
- **`Random`** is the Park–Miller generator (16807, 2^31 − 1), returning the low 16 bits.
- **`SeedFill`/`CalcMask`** are 4-connected.
- **Scaling.** Scaled copies sample at destination pixel centres when enlarging and average when shrinking onto direct pixels.
- **`CreateNewPort`** doesn't change the current port and has no pixels. **`CreateNewPortForCGDisplayID`** has pixels only for the main display.
- **Window port pixel maps** are `k32BGRAPixelFormat` in guest memory, with bounds equal to portRect. That is the format of the host buffer they replace and the native-endian format on Intel.
- **Recording pictures.**
  - The recorded pen mode starts unknown in version 2 pictures, which is what Listing A-5 shows: `PnMode` before the first paint.
  - Non-rectangular regions in pictures use this implementation's band format. Foreign region data is played as its bounding box.
  - A second `OpenPicture` while one is open returns NULL.
- **Picture Utilities.** `GetPictInfo` custom colour-pick methods give `pictInfoIDErr`. `medianMethod` picks colours spread across the used range.
- **`QDPictGetBounds`** has its origin at (0,0).
- **`GetMaskTable`** returns the three-group table described in Phase 5.
- **`OffscreenVersion`** returns 0x130. **`PMgrVersion`** returns 0x202, System 7's.
- **Palettes.** `NewPalette` pads with black. `GetPalette((WindowRef)-1)` is the application palette. `HasDepth` returns the depth when it matches.
- **Created devices.** `NewGDevice` devices are `clutType` with empty tables. `DeviceLoop` calls once with the main device.
- **`QDGetCursorNameForSystemCursor`** names are `com.apple.qd.` followed by the enum name in lower case without `kQDX` and `Cursor` (for example `com.apple.qd.arrow`, `com.apple.qd.ibeam`).
- **Custom transfer procs** are called per horizontal run with 32-bit ARGB buffers.
- **Phase 1 implementation.**
  - **Thin ovals.** The middle row (or two rows) and the middle column (or two columns) of the rectangle always belong to the oval, as well as the pixels the pixel-centre test admits. Without this a 2-pixel-wide, 20-pixel-tall oval would leave its top and bottom rows empty and not touch its rectangle. Round-rect corners and wedges use the same ovals. For ordinary ovals the extra rule adds nothing.
  - **A hidden pen hides every verb.** While `pnVis` < 0, frame, paint, erase, invert and fill draw nothing, and neither do lines. `OpenPicture`, `OpenRgn` and `OpenPoly` hide the pen so that what they collect isn't drawn, and that includes erasing and filling. Text advances the pen but draws nothing either. `CopyBits` still draws.
  - **`FramePoly`** paints the union of its segments' pen regions once, so `patXor` doesn't cancel itself where segments meet. It doesn't close the polygon; `PaintPoly` and the other verbs do.
  - **`srcXor`/`notSrcXor` on indexed pixels** XOR the destination index with the source's index or its complement. Black is the all-ones index of the standard tables, so a black source inverts, as the direct rule says.
  - **`transparent`** compares the source pixel with the background colour converted to the source's own format.
  - **1-bit destinations** use Table 4-2: `blend` becomes `srcCopy`; `addOver`, `subOver` and `hilite` become `srcXor`; `addPin` and `addMax` become `srcBic`; `subPin`, `adMin` and `transparent` become `srcOr`.
  - **Indexed colour matching** remembers recent results per thread, keyed by the table handle and its `ctSeed`.
  - **`PtToAngle`** rounds to the nearest degree. **`SlopeFromAngle`** clamps the slope at 90° to the `Fixed` range. **`AngleFromSlope`** rounds.
  - **`StuffHex`** with an odd number of digits puts the last digit in the high nibble of its byte and keeps the low nibble.
  - **`RectInRgn`** keeps answering from the bounding box, as `tests/guest/carbon_misc.c` expects.
  - **Window ports** keep their opaque handle, which now maps to a `CGrafPort` record in guest memory made with the window. The pen, colours, patterns, text state, clip and visible regions live there, as they do for GWorlds, which replaces the `port_colors` and `text_state` side tables. Until Phase 3 the record's `portPixMap` is NULL and drawing reaches the host bitmap as before.
- **Phase 2 implementation.**
  - **Collecting a region.** `rgnSave` holds a small handle that names the collection. Framed shapes are XORed into it as regions, which gives the same odd-count rule as their boundaries. Lines and framed polygon edges add their crossings of each pixel row's centre line. An open path's last crossing in a row has no partner and is dropped.
  - **`ScrollRect`** moves the pixels inside r ∩ portRect ∩ the visible and clip regions ∩ the pixel map's bounds, the same clip as shape drawing. The vacated part is erased with the background pattern whatever the pen's visibility.
  - **Seed fills.** A seed pixel that is black (`SeedFill`) or outside the bits gives an empty mask. A `matchProc` gets the pixel's `RGBColor` and a `long` position set to 0, and its Boolean result is the match. `matchData` is put in the current device's `gdRefCon` while the procedure runs, then restored.
  - **`SetPortBits`** with a `BitMap` describes it in a pixel map owned by the port, with the 1-bit gray table. With a `PixMap` record it copies the record into that pixel map. With the `portBits` of a colour port (`rowBytes` flags `0xC000`) it uses that port's pixel map handle.
  - **`MovePortTo`** on a port without a pixel map takes (0,0) as the bounds' top-left.
  - **`QDSaveRegionBits`** saves raw pixel values of the current port. `QDRestoreRegionBits` writes them back into the current port.
  - **`SyncCGContextOriginWithPort`** concatenates the inverse of the context's transform, which returns it to the bitmap's own space: origin at the bottom left, y up. That is the space the contexts `QDBeginCGContext` makes start in.
  - **The current port's pixels**, for `CopyBits` clipping, are its `portBits` (what `GetPortBitMapForCopyBits` returns), its pixel map handle, or a window port's handle.
  - **`QDRegionToRects`** reverses the band order for `kQDParseRegionFromBottom` and the spans within a band for `kQDParseRegionFromRight`. The rectangle it passes lives in scratch guest memory for the call.
  - **`ClipCGContextToRegion`** with an empty region clips everything away.
  - **`IsValidRgnHandle`** also requires the box to be the tightest one and the data to be in the canonical form, so a region this implementation wrote is valid and a hand-edited one may not be.
- **Phase 3 implementation.**
  - **`UpdateGWorld` works in place.** The `GWorldPtr` and its `PixMapHandle` stay the same; the pixels, table, pixel map fields, device and port rectangle are replaced. A move without any other change returns `alignPix`, no change returns 0, and anything else returns `reallocPix` plus `newDepth`, `mapPix`, `clipPix` or `stretchPix` as they applied. The flag values are `QDOffscreen.h`'s (the old code returned 1, which is `pixPurge`, for a reallocation).
  - **`UpdateGWorld` with depth 0** keeps the GWorld's current format, so QuickTime's GWorlds keep theirs. `NewGWorld` with depth 0 makes 32-bit pixels, and its rectangle is a place on the screen: only its size is kept, the port and the pixel map start at 0,0. `GetWindowPortBounds` returns the port rectangle, so it follows `SetOrigin`.
  - **`QTNewGWorld` and `QTNewGWorldFromPtr`** keep their explicit pixel format and ignore `noNewDevice`. With `noNewDevice`, `NewGWorld` shares the given device, which `DisposeGWorld` leaves alone.
  - **`NewPixMap`** has a NULL base address. Its "empty" colour table is an 8-byte `ColorTable` with `ctSize` -1 and a new seed. `CopyPixMap` disposes of the destination's previous table before giving it a copy of the source's.
  - **`MakeRGBPat`** makes an 8×8 2-bit pixel map (`k2IndexedPixelFormat`, `rowBytes` 2 with the pixel-map flag) whose one-entry table holds the colour, and 16 bytes of zero pattern data. On an indexed destination it draws as a 2×2 dither of up to four of the destination's colours, chosen so that their sum comes closest to four times the colour.
  - **`colReqErr`** is -1. The 10.6 headers don't define it, and *Advanced Color Imaging* names it without a value.
  - **The Color Manager.** `RealColor` is true on a direct device. `MakeITable` with a NULL table or inverse table uses the current device's. `ProtectEntry`, `ReserveEntry` and `SetEntries` give the table a new `ctSeed`, which also drops cached matches. Search and complement procedures belong to the device that was current when they were added.
  - **`NewGDevice`** stores `mode` in `gdMode`, gives the device a zeroed pixel map with an empty table, and a 6-byte inverse table header.
  - **Palettes.** A palette is attached to a window (a window port means its window), to a GWorld or other port, or for `(WindowRef)-1` to the application. Its update mode lives in `pmDataFields[0]`: `SetPalette` stores `pmAllUpdates` for true and `pmNoUpdates` for false, and `NSetPalette` and `SetPaletteUpdates` store theirs.
  - **`CreateNewPortForCGDisplayID`** sizes its pixels to the current display mode. While the display is captured, `QDFlushPortBuffer` shows them in a borderless window over the main screen at `NSMainMenuWindowLevel` + 1, scaled to fit. Headless runs show nothing, so this path is untested here.
  - **Window back buffers** have rows padded to 32 bytes. The memory is freed when the `CGContext` over it is released, so a context the guest retained through `CreateCGContextForPort` keeps it alive. `GetGWorldPixMap` on a window port returns its pixel map, as `GetPortPixMap` does, and `GetPortBitMapForCopyBits` returns the window port record's `portBits` like any other port's.
  - **The main device** is now made of Memory Manager handles.
  - **Test fix.** `quickdraw_gworld.c` converts `gw` to 16 bits ("newDepth") and then drew its pixel-pattern rows into it, while `qd_rows` and `qd_rgb` read 32-bit ARGB pixels. The expected rows are those of a 32-bit port. The test now returns `gw` to 32 bits (`UpdateGWorld(&gw, 32, &large, NULL, NULL, 0)`) before the pattern section. No expected line changed.
- **Phase 4 implementation.**
  - **`QDPictGetBounds`** of an extended version 2 picture is its header's srcRect converted to 1/72-inch units (width × 72 / hRes, height × 72 / vRes); for other pictures it is `picFrame`'s size. `QDPictToCGContext.h` gives the bounds "in the default user space with one unit = 1/72 inch". For pictures made by `OpenCPicture`, whose `picFrame` is that same rectangle, the two agree. `quickdraw_picture.c`'s hand-built file has `picFrame` (0,0,8,16) with a 144 dpi, 16×8 srcRect, and its expected 0 0 8 4 follows the header.
  - **What each recorded opcode carries.** Frames and lines carry the pen size, pen mode, pen pattern and colours; paint the pen mode, pattern and colours; erase the background pattern and colours; fill the fill pattern and colours; invert nothing but the clip. The op colour and highlight colour are written only before an arithmetic or `hilite` pen mode uses them. Text carries the font, face, mode, size, extras and colours, and `CopyBits` the colours.
  - **Recorded forms.** Lines are always `0020` (pnLoc, newPt). Text is `0028` at the pen, in runs of up to 255 bytes. A pixel pattern is written again only when the port points at a different pattern handle. `CopyBits` into the current port records its source: a 1-bit `BitMap` as a bitmap, other indexed pixels with their colour table, direct pixels as 32-bit packType 4.
  - **Playback state.** `DrawPicture` starts from Table 4-3's pen, patterns, colours and text state; the pen location is left where it was. Pen size, oval size and text size are scaled by the destination-to-source ratio of each axis, at least 1; arc angles are not scaled. `Origin` opcodes add up to an offset subtracted from later coordinates. `HiliteMode` clears bit 0 of `HiliteMode`. `TxRatio`, `lineJustify`, `glyphState` and the reserved opcodes are skipped. A picture that runs past its data stops there and sets `QDError` to `noMemForPictPlaybackErr`. A NULL `dstRect` means `picFrame`.
  - **Picture Utilities.** `uniqueColors` counts the distinct colours of colour opcodes and pixel data; the default black and white are not added. `fontHandle` holds a `FontSpec` per font ID seen, with `sysFontID` equal to `pictFontID`, and `fontNamesHandle` the names `fontName` opcodes gave, as Pascal strings.
  - **`QDPictDrawToCGContext`** plays into a 32-bit GWorld the size of the rectangle in device space and draws its pixels into the rectangle as premultiplied ARGB, so untouched pixels are transparent.
  - **Pixel rows in pictures.** Whether a row's byte count is a word now depends on the pixel map's `rowBytes` (> 250), as Appendix A says, not on the unpacked row length. This also fixes the graphics importers' decoder for direct pixel maps 63 to 83 pixels wide. `BitsRect` and `BitsRgn` (`0090`, `0091`) rows are read unpacked.
  - **`NCMBeginMatching`** returns one shared opaque reference.
- **Phase 5 implementation.**
  - **Standard procedures in `grafProcs`.** A field that is NULL or holds the standard routine's address (what `SetStdProcs` stores) runs the standard routine without a call into guest code.
  - **Arguments for guest procedures.** Rectangles are passed as scratch copies in guest memory. `textProc` gets `numer` and `denom` of (1,1), and `txMeasProc` pointers to (1,1) and a scratch `FontInfo`. `LineTo` and `Line` set the pen to the new point after a custom `lineProc` returns. A `bitsProc` called during picture playback gets a temporary `PixMap` record (not a handle) over a copy of the decoded pixels, and a temporary mask region.
  - **`putPicProc`** receives the whole picture, header included, in pieces of at most 32000 bytes. `ClosePicture` sets `picSize` from the bytes it emitted; when the procedure didn't append to the handle, the handle becomes the 10-byte `picSize` and `picFrame`.
  - **`getPicProc`.** `DrawPicture` reads `picSize` and `picFrame` from the handle and the rest through `getPicProc`, asking for exactly the bytes it needs next, so a custom `opcodeProc` that reads its own data stays in step. `StdGetPic` reads from the picture being played. `opcodeProc` gets the picture's frame (srcRect for extended pictures) as `fromRect`, `dstRect` as `toRect`, and version 2.
  - **Custom transfer procedures** apply to shapes, lines and `CopyBits`/`StdBits` into the current port. Text, `CopyBits` into a port that isn't current, `CopyMask` and `CopyDeepMask` don't call them. For patterns the source pixels are the colours the mode produced. Every buffer is 32-bit ARGB, bytes A R G B; `destBounds` is the destination pixel map's bounds. The flags are stored and otherwise unused.
  - **`ShieldCursor`** takes `shieldRect` minus `offsetPt` as the global rectangle, `offsetPt` being the port's bounds top-left as *Inside Macintosh* describes. It hides the cursor only when the pointer is inside, and otherwise changes nothing.
  - **`GetMaskTable`** is 48 words, 96 bytes: the three groups of 16 masks at byte offsets 0, 32 and 64. A 48-byte table could not hold three groups of 16 word masks.
  - **Colour cursors.** Pixels whose mask bit is clear and whose `crsr1Data` bit is set would invert the screen; `NSCursor` can't, so they show black.
  - **`QDGetCursorData`** uses the last `Cursor` given to `SetCursor`, or `InitCursor`'s arrow. Colour, theme and named cursors aren't tracked, so they leave that image. A data bit makes an opaque black pixel, a mask bit alone an opaque white one, and anything else is transparent.
  - **Text flags.** `QDSwapTextFlags` swaps one process-wide word; `QDSwapPortTextFlags` keeps a word per port. Both return the word without changing it when the new value is `kQDDontChangeFlags` (0xFFFFFFFF), "to request the current state, without changing anything" (`QuickdrawAPI.h`); the Phase 5 code stored it. `SwapQDTextFlags` is the same bridge as `QDSwapTextFlags` (Phase 6).
  - **Test fix.** `quickdraw_procs.c` printed `Cursor.data[0]` and `mask[0]` with `%04x`, but `Bits16` is an array of signed `short`, so `0x8000` printed as `ffff8000`. The `printf` now casts both to `unsigned short`. No expected line changed.

## History

- Specification and tests: the commit that adds this file. Written from the sources above, the 10.6 SDK headers and the repository's tree at `921ca16`. The text and Font Manager phase was written the same way into `text-drawing.md`.
- Phase 1 was implemented from this specification by a separate session that had only this document, the tests, the 10.6 SDK headers, Apple's public documentation and black-box runs, in the commit that adds this line. `quickdraw_pen`, `quickdraw_shapes`, `quickdraw_modes` and `quickdraw_geometry` passed with their expected output unchanged. The commit also lays ground the later phases use: the region engine with the in-handle band format (Correction 11), a `CGrafPort` record in guest memory for every port, including window ports, with real `grafVars` and pattern handles and the (-32768,…) clip (Correction 13), and the whole transfer-mode blitter, which also gives `CopyMask` its per-component weighting (Correction 7) and averages when shrinking. Table 4-2 was read in Apple's archived HTML edition of *Imaging With QuickDraw* (`QuickDraw-199.html`). The ten-game sweep (all ten "ok", first frames matching main's apart from animation progress) and the iMovie HD smoke run (the clip imported and shown on the timeline) matched main.
- Phase 2 was implemented the same way in the commit that adds this line. `quickdraw_regions` and `quickdraw_copybits` passed with their expected output unchanged. `quickdraw_ports` matched except for its "defining picture" line, which needs Phase 4's `OpenPicture`; its expected file is renamed with Phase 4. `GlobalToLocal` and `LocalToGlobal` moved from `carbon_windows.m` onto the bounds-origin rule (Correction 9), and `CopyBits` into the current port is clipped to its clip and visible regions (Correction 6). The sweep and the iMovie HD smoke run matched main.
- Phase 3 was implemented the same way in the commit that adds this line. `quickdraw_layout` passed unchanged and `quickdraw_gworld` after the test fix under Decisions. Window ports' back buffers moved into guest memory: a scratch program (not committed) found their pixel map `k32BGRAPixelFormat` with bounds equal to portRect, saw `PaintRect`, a direct write, `CGContextFillRect` through `QDBeginCGContext` and `CopyBits` from a GWorld in the same buffer, moved by `SetOrigin`, and kept the same handle across `SizeWindow`. In the ten-game sweep Bejeweled 2 and Zuma call `GetWindowPort` once for their OpenGL setup, and Chuzzle and Feeding Frenzy draw through OpenGL (Feeding Frenzy captures the display and gets a NULL `CGDisplayBaseAddress` on main too); all ten stayed "ok" with first frames matching main's. The iMovie HD smoke run matched main.
- Phase 4 was implemented the same way in the commit that adds this line. `quickdraw_picture` passed with its expected output unchanged, including Listings A-5 and A-6 byte for byte, and `quickdraw_ports` now passes too. `DrawPicture` became a player that replays opcodes through the port's drawing routines; `qt_pict.c`'s bitmap and QuickTime opcode decoders feed both it and the graphics importers' canvas decoder. In the iMovie HD smoke run iMovie makes no picture calls; it matched main, as did the sweep.
- Phase 5 was implemented the same way in the commit that adds this line. `quickdraw_procs` passed after the test fix under Decisions. A scratch program (not committed) checked what no test covers: a `putPicProc` that forwards to `StdPutPic` sees all 70 bytes of a picture, a `getPicProc` that forwards to `StdGetPic` plays one correctly, a custom transfer procedure's results reach the pixels, and `GetMaskTable` and `QDGetCursorData` give what Decisions describes. The sweep and the iMovie HD smoke run matched main, and so did iMovie's Editing › Titles pane on both binaries.
- Phase 6 was implemented as `text-drawing.md` Phase 2 describes; see its History. The text-flags decision above gained `kQDDontChangeFlags`.
