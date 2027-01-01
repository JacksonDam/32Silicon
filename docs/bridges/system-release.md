# Old and new programs

macOS has changed behaviour in two ways over the years, and 32Silicon follows both:

- **For every program** that runs on the new system. 32Silicon goes by the system it reports (`s32_os_release()`): the last release of the newest SDK or system that the program's file or Info.plist names, between 10.6 and 10.14, or `S32_OS_VERSION`.
- **For newly linked programs only.** Apple's frameworks ask which SDK the main program was linked with and keep the old behaviour for the old ones. 32Silicon goes by the program's SDK (`s32_sdk_release()`): the `sdk` field of `LC_VERSION_MIN_MACOSX`, or, in files from before that field, the version of libSystem the program was linked with, as dyld did (88.1.3 is 10.4, 111 is 10.5, 123 is 10.6, 159 is 10.7, 169.3 is 10.8, 1197 is 10.9). `S32_SDK_VERSION=10.N` overrides it.

Today's frameworks still know nearly all of these rules, but they look at the runtime's SDK, which is new, so the old answers have to be given by the bridges.

## By the program's SDK

| What | Until | From then on | Known from |
|---|---|---|---|
| `getBytes:range:` and `rangeOfString:options:range:` with a range past the end | 10.5: cut off | `NSRangeException` | Foundation notes, probe |
| `numberFromString:`, `dateFromString:` and `getObjectValue:forString:errorDescription:` with something after the value | 10.5: the value | nil, an error | Foundation notes, probe |
| Copying, moving or linking no file (nil) | 10.5: NO | `NSInvalidArgumentException` | Foundation notes, probe |
| `setPropertyList:forType:` with something else | 10.6: YES, nothing on the pasteboard | `NSInvalidArgumentException` | AppKit notes, probe |
| Numbers formatted for a locale (`localizedStringWithFormat:`, `initWithFormat:locale:`, `CFStringCreateWithFormat`, `descriptionWithLocale:`) | 10.7: only the decimal point is the locale's | thousands separators, digits and signs too | Foundation notes, CFString.c, probe |
| Smart quotes and dashes in a new text view | 10.8: off | as the user has set them | probe |
| A file URL made from a path | 10.9: `file://localhost/tmp` | `file:///tmp` | CFURL.c |
| `http:` addresses in `NSURLConnection` and what is built on it | 10.10: loaded | refused by App Transport Security (error -1022), unless the Info.plist allows them | Foundation notes, probe |
| Height of a new table's header | 10.10: 17 | 28 | probe |
| `NSAnimationEaseOut` | 10.11: the ease-in curve from the end to the start | slows down towards the end | AppKit notes, probe |
| `imagePosition` | 10.11: `NSImageLeft`, `NSImageRight` | also `NSImageLeading`, `NSImageTrailing` | NSCell.h |

These have ended after the last SDK that builds 32-bit programs, so every program gets the old behaviour: row height 17, spacing 3 by 2 and indentation 16 in tables (10.15 and macOS 11), OpenGL views without the best resolution (10.15), views that clip to their bounds (macOS 14), path parameters after `;` in URLs (10.15), downloads of `NSURLDownload` that go on while a modal window is open (now only in the default mode of the run loop), the layout of a `CGImage` with a spare byte, windows changed by other threads.

## By the reported system

| What | Until | From then on | Known from |
|---|---|---|---|
| `FILE/rsrc` opens the resource fork | 10.6 | only `FILE/..namedfork/rsrc` | hfs_lookup.c |
| `-psn_` argument from the Finder | 10.8 | none | see `S32_OPENED_FROM_FINDER` |
| A content view over the whole window covers the title bar | 10.9 | the title bar is a view above it | AppKit notes |
| Names in `AppleLanguages` | 10.11: `de`, `zh-Hans` | with regions: `de-DE`, `zh-Hans-CN` | TN2418 |
| WebKit names the host of a local page's address | 10.11 | `file:///` | WebKit |
| Thread values below a thread's pointer | 10.6, 10.7 and later have different places | | xnu, Libc |

## Known differences

- `NSXMLParser` goes on after a fatal error up to the 10.5 SDK. Here it stops.
- Radio buttons with the same superview and action turn each other off since the 10.8 SDK. Here they always do.
- `[error userInfo]` is nil without a dictionary up to the 10.7 SDK. Here it is an empty dictionary.
- Named images stay for good up to the 10.8 SDK. Today's AppKit keeps them as well; no release was seen within 70 seconds.
- An image given a name with `setName:` was only weakly known by it up to 10.9. Here the name keeps it.
- Numbers with a decimal point stand without quotes in the description of a collection for a locale up to the 10.5 SDK. Here they have them.
- Bundles made from a relative path answered with the relative path up to the 10.6 SDK. Here the path is absolute.

## Tests

`sdk_rules`, `sdk_rules_old`, `sdk_rules_subclasses` and `system_rules` run themselves again for each version, `sdk_of_files` writes programs with different load commands, `http_by_sdk` asks from inside an app.
