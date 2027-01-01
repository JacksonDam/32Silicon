#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <Carbon/Carbon.h>
#include <objc/runtime.h>

#include "objc_internal.h"
#include "carbon_files.h"
#include "handles.h"
#include "shown_folder.h"
#include "../log.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

BRIDGE(b_NSHFSTypeCodeFromFileType)
{
    NSString *type = objc_from_guest(A(c, 0));
    R32(c, type ? NSHFSTypeCodeFromFileType(type) : 0);
}

BRIDGE(b_NSFileTypeForHFSTypeCode) { R32(c, objc_to_guest(NSFileTypeForHFSTypeCode(A(c, 0)))); }

BRIDGE(b_NSHFSTypeOfFile)
{
    NSString *path = objc_from_guest(A(c, 0));
    R32(c, objc_to_guest(path ? NSHFSTypeOfFile(path) : nil));
}

BRIDGE(b_NSOpenStepRootDirectory) { R32(c, objc_to_guest(NSOpenStepRootDirectory())); }
BRIDGE(b_NSDisableScreenUpdates) { (void)c; }
BRIDGE(b_NSEnableScreenUpdates) { (void)c; }

BRIDGE(b_CopyThemeIdentifier)
{
    if (A(c, 0)) gw32(A(c, 0), s32_cf_to_guest(CFSTR("com.apple.theme.appearance.aqua")));
    R32(c, noErr);
}

static OSStatus item_info(CFURLRef url, uint32_t which, uint32_t out)
{
    LSItemInfoRecord info;
    memset(&info, 0, sizeof(info));
    char path[PATH_MAX];
    int shown = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)) && s32_is_shown_folder(path);
    const char *folder = shown ? s32_behind_link(path) : NULL;
    if (shown) url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)folder, (CFIndex)strlen(folder), true);
    OSStatus s = url ? LSCopyItemInfoForURL(url, (LSRequestedInfo)which, &info) : (OSStatus)fnfErr;
    if (shown && url) CFRelease(url);
    if (out) {
        memset(g2h(out), 0, 24);
        gw32(out, info.flags);
        gw32(out + 4, info.filetype);
        gw32(out + 8, info.creator);
        gw32(out + 12, info.extension ? s32_cf_to_guest(info.extension) : 0);
    }
    return s;
}

BRIDGE(b_LSCopyItemInfoForRef)
{
    const char *path = s32_fsref_path(A(c, 0));
    CFURLRef url = path ? CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false)
                        : NULL;
    R32(c, (uint32_t)item_info(url, A(c, 1), A(c, 2)));
    if (url) CFRelease(url);
}

BRIDGE(b_LSCopyItemInfoForURL)
{
    R32(c, (uint32_t)item_info((CFURLRef)s32_cf_from_guest(A(c, 0)), A(c, 1), A(c, 2)));
}

static NSString *guest_ns_string(uint32_t value)
{
    id object = objc_from_guest(value);
    return [object isKindOfClass:[NSString class]] ? object : nil;
}

BRIDGE(b_NSAccessibilityRoleDescription)
{
    NSString *role = guest_ns_string(A(c, 0));
    R32(c, role ? objc_to_guest(NSAccessibilityRoleDescription(role, guest_ns_string(A(c, 1)))) : 0);
}

BRIDGE(b_NSAccessibilityRoleDescriptionForUIElement)
{
    id element = objc_from_guest(A(c, 0));
    R32(c, element ? objc_to_guest(NSAccessibilityRoleDescriptionForUIElement(element)) : 0);
}

BRIDGE(b_NSAccessibilityActionDescription)
{
    NSString *action = guest_ns_string(A(c, 0));
    R32(c, action ? objc_to_guest(NSAccessibilityActionDescription(action)) : 0);
}

/* private; ids are given out by NSAccessibility for elements that ask for one */
BRIDGE(b_NSAccessibilityUnregisterUniqueIdForUIElement) { (void)c; }

BRIDGE(b_NSAccessibilityUnignoredAncestor)
{
    id element = objc_from_guest(A(c, 0));
    R32(c, element ? objc_to_guest(NSAccessibilityUnignoredAncestor(element)) : 0);
}

BRIDGE(b_NSAccessibilityUnignoredDescendant)
{
    id element = objc_from_guest(A(c, 0));
    R32(c, element ? objc_to_guest(NSAccessibilityUnignoredDescendant(element)) : 0);
}

BRIDGE(b_NSAccessibilityUnignoredChildren)
{
    id list = objc_from_guest(A(c, 0));
    R32(c, [list isKindOfClass:[NSArray class]] ? objc_to_guest(NSAccessibilityUnignoredChildren(list)) : 0);
}

BRIDGE(b_NSAccessibilityUnignoredChildrenForOnlyChild)
{
    id element = objc_from_guest(A(c, 0));
    R32(c, element ? objc_to_guest(NSAccessibilityUnignoredChildrenForOnlyChild(element)) : 0);
}

BRIDGE(b_NSAccessibilityPostNotification)
{
    id element = objc_from_guest(A(c, 0));
    NSString *name = guest_ns_string(A(c, 1));
    if (element && name) NSAccessibilityPostNotification(element, name);
}

BRIDGE(b_NSDictionaryOfVariableBindings)
{
    NSMutableDictionary *found = [NSMutableDictionary dictionary];
    uint32_t at = c->sp + 8;
    for (NSString *name in [guest_ns_string(A(c, 0)) componentsSeparatedByString:@","]) {
        id value = objc_from_guest(at == c->sp + 8 ? A(c, 1) : gr32(at));
        at += 4;
        name = [name stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        if (!value) {
            NSString *why = [NSString stringWithFormat:@"'%@' is nil. NSDictionaryOfVariableBindings takes no nil values.", name];
            objc_throw_to_guest(c, [NSException exceptionWithName:NSInternalInconsistencyException reason:why userInfo:nil]);
            return;
        }
        [found setObject:value forKey:name];
    }
    R32(c, objc_to_guest(found));
}

/* Not documented. Programs give the window's number, its frame and two corner radii, each after a word that was always 0. */
BRIDGE(b_NSShapeRoundedWindow)
{
    NSWindow *window = [NSApp windowWithWindowNumber:(int32_t)A(c, 0)];
    NSView *all = [[window contentView] superview];
    CGFloat top = AF(c, 3), bottom = AF(c, 5);
    R32(c, 0);
    if (!all || !(top >= 0) || !(bottom >= 0)) return;
    [all setWantsLayer:YES];
    CALayer *layer = [all layer];
    layer.cornerRadius = MAX(top, bottom);
    layer.maskedCorners = (top > 0 ? kCALayerMinXMaxYCorner | kCALayerMaxXMaxYCorner : 0) | (bottom > 0 ? kCALayerMinXMinYCorner | kCALayerMaxXMinYCorner : 0);
    layer.masksToBounds = YES;
    [window invalidateShadow];
}
ON_MAIN(b_NSShapeRoundedWindow)

static const struct bridge_def defs[] = {
    BFN("__NSShapeRoundedWindow", b_NSShapeRoundedWindow_main),
    BFN("__NSDictionaryOfVariableBindings", b_NSDictionaryOfVariableBindings),
    BFN("_NSHFSTypeCodeFromFileType", b_NSHFSTypeCodeFromFileType),
    BFN("_NSFileTypeForHFSTypeCode", b_NSFileTypeForHFSTypeCode),
    BFN("_NSHFSTypeOfFile", b_NSHFSTypeOfFile),
    BFN("_NSOpenStepRootDirectory", b_NSOpenStepRootDirectory),
    BFN("_NSDisableScreenUpdates", b_NSDisableScreenUpdates),
    BFN("_NSEnableScreenUpdates", b_NSEnableScreenUpdates),
    BFN("_CopyThemeIdentifier", b_CopyThemeIdentifier),
    BFN("_LSCopyItemInfoForRef", b_LSCopyItemInfoForRef),
    BFN("_LSCopyItemInfoForURL", b_LSCopyItemInfoForURL),
    BFN("_NSAccessibilityRoleDescription", b_NSAccessibilityRoleDescription),
    BFN("_NSAccessibilityRoleDescriptionForUIElement", b_NSAccessibilityRoleDescriptionForUIElement),
    BFN("_NSAccessibilityActionDescription", b_NSAccessibilityActionDescription),
    BFN("_NSAccessibilityUnignoredAncestor", b_NSAccessibilityUnignoredAncestor),
    BFN("_NSAccessibilityUnregisterUniqueIdForUIElement", b_NSAccessibilityUnregisterUniqueIdForUIElement),
    BFN("_NSAccessibilityUnignoredDescendant", b_NSAccessibilityUnignoredDescendant),
    BFN("_NSAccessibilityUnignoredChildren", b_NSAccessibilityUnignoredChildren),
    BFN("_NSAccessibilityUnignoredChildrenForOnlyChild", b_NSAccessibilityUnignoredChildrenForOnlyChild),
    BFN("_NSAccessibilityPostNotification", b_NSAccessibilityPostNotification),
};

void bridge_ns_functions_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
