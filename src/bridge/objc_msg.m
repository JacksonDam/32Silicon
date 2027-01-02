#include <ffi/ffi.h>

#include "window_surface.h"
#include "cgdisplay.h"
#include "cocoa_display.h"
#include "objc_internal.h"
#include "method_types.h"
#include "printing.h"
#include "glcontext.h"
#include "../log.h"
#include "../ending.h"
#include "../record.h"
#include "thread_alert.h"
#include "ui_threads.h"

#import <AppKit/AppKit.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

@interface NSInvocation (S32Private)
- (void)invokeUsingIMP:(IMP)imp;
@end

enum { R_VOID, R_INT, R_FLOAT, R_STRUCT_REGS, R_STRUCT_MEM };
enum { K_VALUE, K_POINTER, K_POINTER_CONVERT, K_BLOCK, K_OPAQUE, K_CGL_CONTEXT, K_CGL_FORMAT, K_TEXT_ALIGNMENT, K_PRINT };
enum {
    SP_NONE,
    SP_FORMAT,
    SP_VALIST,
    SP_LIST,
    SP_PAIRS,
    SP_FASTENUM,
    SP_METHOD_FOR,
    SP_INSTANCE_METHOD_FOR,
    SP_BYTES,
    SP_MUTABLE_BYTES,
    SP_BITMAP,
    SP_REPLACE,
    SP_FOCUS,
    SP_SORT_FUNCTION,
    SP_PIXEL,
    SP_NEXT_EVENT,
    SP_POST_EVENT,
    SP_CONTENT_VIEW,
    SP_IN_FULL_SCREEN,
    SP_FILE,
    SP_PATH,
    SP_GRADIENT,
    SP_TEXT_EDITING,
    SP_STRING_VALUE,
    SP_WEB_ADDRESS,
    SP_CODE_VALUES,
    SP_PERFORM,
    SP_RESPONDS,
    SP_OUTLET,
    SP_REDRAW,
    SP_DISPLAY,
    SP_UNCOVER,
    SP_PREDICATE,
    SP_KEYED,
    SP_MODE,
    SP_PLACE,
    SP_PLACE_ORDER,
    SP_GEOMETRY,
    SP_WRITES,
    SP_KEPT,
    SP_APPLICATION,
    SP_LOCK,
    SP_UNLOCK,
    SP_SLEEP,
    SP_CONDITION,
    SP_SIGNAL,
    SP_OPERATIONS,
};

struct parg {
    char *htype;
    char *gtype;
    char *hpointee;
    char *gpointee;
    uint32_t hsize;
    uint32_t gsize;
    uint32_t goff;
    uint32_t pointee_hsize;
    uint32_t pointee_gsize;
    int kind;
    int count_arg;
    int count_kind;
    int count_from;
    int out_only;
    int readonly;
    char hleaf;
    char gleaf;
    char hcode;
};

struct plan {
    SEL sel;
    char *htypes;
    int nargs;
    struct parg *args;
    struct parg ret;
    int ret_kind;
    int ret_alignment;
    int fast;
    int simple;
    uint32_t guest_bytes;
    int special;
    int special_arg;
    int special_arg2;
    SEL replacement;
    NSMethodSignature *signature;
    char ret_hleaf;
    char ret_gleaf;
    char ret_float;
    int ret_shared;
    int ret_cf;
    int changes_object;
    int ui; /* see ui_threads.h */
    void (*fresh)(id);
    id (*adopt)(id);
    IMP original;
};

struct special {
    const char *name;
    int kind;
    int arg;
    int arg2;
    const char *replacement;
};

static const struct special specials[] = {
    {"stringWithFormat:", SP_FORMAT, 0, -1, NULL},
    {"initWithFormat:", SP_FORMAT, 0, -1, NULL},
    {"localizedStringWithFormat:", SP_FORMAT, 0, -1, NULL},
    {"stringByAppendingFormat:", SP_FORMAT, 0, -1, NULL},
    {"appendFormat:", SP_FORMAT, 0, -1, NULL},
    {"initWithFormat:locale:", SP_FORMAT, 0, -1, NULL},
    {"raise:format:", SP_FORMAT, 1, -1, NULL},
    {"alertWithMessageText:defaultButton:alternateButton:otherButton:informativeTextWithFormat:", SP_FORMAT, 4, -1, NULL},
    {"initWithFormat:arguments:", SP_VALIST, 0, 1, "initWithFormat:"},
    {"initWithFormat:locale:arguments:", SP_VALIST, 0, 2, "initWithFormat:locale:"},
    {"raise:format:arguments:", SP_VALIST, 1, 2, "raise:format:"},
    {"handleFailureInMethod:object:file:lineNumber:description:", SP_FORMAT, 4, -1, NULL},
    {"handleFailureInFunction:file:lineNumber:description:", SP_FORMAT, 3, -1, NULL},
    {"logMessage:", SP_FORMAT, 0, -1, NULL},
    {"predicateWithFormat:", SP_PREDICATE, 0, -1, "predicateWithFormat:argumentArray:"},
    {"predicateWithFormat:arguments:", SP_PREDICATE, 0, 1, "predicateWithFormat:argumentArray:"},
    {"expressionWithFormat:", SP_PREDICATE, 0, -1, "expressionWithFormat:argumentArray:"},
    {"expressionWithFormat:arguments:", SP_PREDICATE, 0, 1, "expressionWithFormat:argumentArray:"},
    {"filterWithName:keysAndValues:", SP_KEYED, 0, -1, "filterWithName:withInputParameters:"},
    {"samplerWithImage:keysAndValues:", SP_KEYED, 0, -1, "samplerWithImage:options:"},
    {"initWithImage:keysAndValues:", SP_KEYED, 0, -1, "initWithImage:options:"},
    {"arrayWithObjects:", SP_LIST, 0, -1, "arrayWithObjects:count:"},
    {"orderedSetWithObjects:", SP_LIST, 0, -1, "orderedSetWithObjects:count:"},
    {"initWithObjects:", SP_LIST, 0, -1, "initWithObjects:count:"},
    {"setWithObjects:", SP_LIST, 0, -1, "setWithObjects:count:"},
    {"dictionaryWithObjectsAndKeys:", SP_PAIRS, 0, -1, "dictionaryWithObjects:forKeys:count:"},
    {"initWithObjectsAndKeys:", SP_PAIRS, 0, -1, "initWithObjects:forKeys:count:"},
    {"countByEnumeratingWithState:objects:count:", SP_FASTENUM, 0, -1, NULL},
    {"methodForSelector:", SP_METHOD_FOR, 0, -1, NULL},
    {"instanceMethodForSelector:", SP_INSTANCE_METHOD_FOR, 0, -1, NULL},
    {"bytes", SP_BYTES, 0, -1, NULL},
    {"mutableBytes", SP_MUTABLE_BYTES, 0, -1, NULL},
    {"bitmapData", SP_BITMAP, 0, -1, NULL},
    {"isKeyWindow", SP_REPLACE, 0, -1, "s32_isKeyWindow"},
    {"stringByExpandingTildeInPath", SP_REPLACE, 0, -1, "s32_stringByExpandingTildeInPath"},
    {"stringByAbbreviatingWithTildeInPath", SP_REPLACE, 0, -1, "s32_stringByAbbreviatingWithTildeInPath"},
    {"URLsForDirectory:inDomains:", SP_REPLACE, 0, -1, "s32_URLsForDirectory:inDomains:"},
    {"URLForDirectory:inDomain:appropriateForURL:create:error:", SP_REPLACE, 0, -1,
     "s32_URLForDirectory:inDomain:appropriateForURL:create:error:"},
    {"fileURLWithPath:", SP_REPLACE, 0, -1, "s32_fileURLWithPath:"},
    {"fileURLWithPath:isDirectory:", SP_REPLACE, 0, -1, "s32_fileURLWithPath:isDirectory:"},
    {"parameterString", SP_REPLACE, 0, -1, "s32_parameterString"},
    {"path", SP_REPLACE, 0, -1, "s32_path"},
    {"relativePath", SP_REPLACE, 0, -1, "s32_relativePath"},
    {"lastPathComponent", SP_REPLACE, 0, -1, "s32_lastPathComponent"},
    {"pathExtension", SP_REPLACE, 0, -1, "s32_pathExtension"},
    {"URLByAppendingPathComponent:", SP_REPLACE, 0, -1, "s32_URLByAppendingPathComponent:"},
    {"URLByAppendingPathExtension:", SP_REPLACE, 0, -1, "s32_URLByAppendingPathExtension:"},
    {"URLByDeletingLastPathComponent", SP_REPLACE, 0, -1, "s32_URLByDeletingLastPathComponent"},
    {"URLByDeletingPathExtension", SP_REPLACE, 0, -1, "s32_URLByDeletingPathExtension"},
    {"initFileURLWithPath:", SP_REPLACE, 0, -1, "s32_initFileURLWithPath:"},
    {"initFileURLWithPath:isDirectory:", SP_REPLACE, 0, -1, "s32_initFileURLWithPath:isDirectory:"},
    {"URLByStandardizingPath", SP_REPLACE, 0, -1, "s32_URLByStandardizingPath"},
    {"filePathURL", SP_REPLACE, 0, -1, "s32_filePathURL"},
    {"getResourceValue:forKey:error:", SP_REPLACE, 0, -1, "s32_getResourceValue:forKey:error:"},
    {"URLByResolvingBookmarkData:options:relativeToURL:bookmarkDataIsStale:error:", SP_REPLACE, 0, -1,
     "s32_URLByResolvingBookmarkData:options:relativeToURL:bookmarkDataIsStale:error:"},
    {"initByResolvingBookmarkData:options:relativeToURL:bookmarkDataIsStale:error:", SP_REPLACE, 0, -1,
     "s32_initByResolvingBookmarkData:options:relativeToURL:bookmarkDataIsStale:error:"},
    {"objectEnumerator", SP_REPLACE, 0, -1, "s32_objectEnumerator"},
    {"keyEnumerator", SP_REPLACE, 0, -1, "s32_keyEnumerator"},
    {"allKeys", SP_REPLACE, 0, -1, "s32_allKeys"},
    {"allValues", SP_REPLACE, 0, -1, "s32_allValues"},
    {"bundlePath", SP_REPLACE, 0, -1, "s32_bundlePath"},
    {"resourcePath", SP_REPLACE, 0, -1, "s32_resourcePath"},
    {"executablePath", SP_REPLACE, 0, -1, "s32_executablePath"},
    {"privateFrameworksPath", SP_REPLACE, 0, -1, "s32_privateFrameworksPath"},
    {"sharedFrameworksPath", SP_REPLACE, 0, -1, "s32_sharedFrameworksPath"},
    {"sharedSupportPath", SP_REPLACE, 0, -1, "s32_sharedSupportPath"},
    {"builtInPlugInsPath", SP_REPLACE, 0, -1, "s32_builtInPlugInsPath"},
    {"pathForAuxiliaryExecutable:", SP_REPLACE, 0, -1, "s32_pathForAuxiliaryExecutable:"},
    {"pathForImageResource:", SP_REPLACE, 0, -1, "s32_pathForImageResource:"},
    {"pathForSoundResource:", SP_REPLACE, 0, -1, "s32_pathForSoundResource:"},
    {"pathForResource:ofType:", SP_REPLACE, 0, -1, "s32_pathForResource:ofType:"},
    {"pathForResource:ofType:inDirectory:", SP_REPLACE, 0, -1, "s32_pathForResource:ofType:inDirectory:"},
    {"pathForResource:ofType:inDirectory:forLocalization:", SP_REPLACE, 0, -1,
     "s32_pathForResource:ofType:inDirectory:forLocalization:"},
    {"currentDirectoryPath", SP_REPLACE, 0, -1, "s32_currentDirectoryPath"},
    {"runningApplicationsWithBundleIdentifier:", SP_REPLACE, 0, -1, "s32_runningApplicationsWithBundleIdentifier:"},
    {"launchedApplications", SP_REPLACE, 0, -1, "s32_launchedApplications"},
    {"activeApplication", SP_REPLACE, 0, -1, "s32_activeApplication"},
    {"absolutePathForAppBundleWithIdentifier:", SP_REPLACE, 0, -1, "s32_absolutePathForAppBundleWithIdentifier:"},
    {"URLForApplicationWithBundleIdentifier:", SP_REPLACE, 0, -1, "s32_URLForApplicationWithBundleIdentifier:"},
    {"fullPathForApplication:", SP_REPLACE, 0, -1, "s32_fullPathForApplication:"},
    {"bundleIdentifier", SP_REPLACE, 0, -1, "s32_bundleIdentifier"},
    {"bundleWithIdentifier:", SP_REPLACE, 0, -1, "s32_bundleWithIdentifier:"},
    {"allFrameworks", SP_REPLACE, 0, -1, "s32_allFrameworks"},
    {"bundleURL", SP_REPLACE, 0, -1, "s32_bundleURL"},
    {"resourceURL", SP_REPLACE, 0, -1, "s32_resourceURL"},
    {"executableURL", SP_REPLACE, 0, -1, "s32_executableURL"},
    {"privateFrameworksURL", SP_REPLACE, 0, -1, "s32_privateFrameworksURL"},
    {"sharedFrameworksURL", SP_REPLACE, 0, -1, "s32_sharedFrameworksURL"},
    {"sharedSupportURL", SP_REPLACE, 0, -1, "s32_sharedSupportURL"},
    {"builtInPlugInsURL", SP_REPLACE, 0, -1, "s32_builtInPlugInsURL"},
    {"URLForAuxiliaryExecutable:", SP_REPLACE, 0, -1, "s32_URLForAuxiliaryExecutable:"},
    {"URLForResource:withExtension:", SP_REPLACE, 0, -1, "s32_URLForResource:withExtension:"},
    {"URLForResource:withExtension:subdirectory:", SP_REPLACE, 0, -1, "s32_URLForResource:withExtension:subdirectory:"},
    {"URLForResource:withExtension:subdirectory:localization:", SP_REPLACE, 0, -1,
     "s32_URLForResource:withExtension:subdirectory:localization:"},
    {"URL", SP_REPLACE, 0, -1, "s32_URL"},
    {"URLs", SP_REPLACE, 0, -1, "s32_URLs"},
    {"mainDocumentURL", SP_REPLACE, 0, -1, "s32_mainDocumentURL"},
    {"mainFrameURL", SP_REPLACE, 0, -1, "s32_mainFrameURL"},
    {"setMainFrameURL:", SP_WEB_ADDRESS, 0, -1, NULL},
    {"loadRequest:", SP_WEB_ADDRESS, 0, -1, NULL},
    {"loadHTMLString:baseURL:", SP_WEB_ADDRESS, 1, -1, NULL},
    {"loadAlternateHTMLString:baseURL:forUnreachableURL:", SP_WEB_ADDRESS, 1, -1, NULL},
    {"loadData:MIMEType:textEncodingName:baseURL:", SP_WEB_ADDRESS, 3, -1, NULL},
    {"abbreviation", SP_REPLACE, 0, -1, "s32_abbreviation"},
    {"localTimeZone", SP_REPLACE, 0, -1, "s32_localTimeZone"},
    {"sharedApplication", SP_APPLICATION, 0, -1, NULL},
    {"abbreviationForDate:", SP_REPLACE, 0, -1, "s32_abbreviationForDate:"},
    {"contentsOfDirectoryAtPath:error:", SP_REPLACE, 0, -1, "s32_contentsOfDirectoryAtPath:error:"},
    {"directoryContentsAtPath:", SP_REPLACE, 0, -1, "s32_directoryContentsAtPath:"},
    {"subpathsAtPath:", SP_REPLACE, 0, -1, "s32_subpathsAtPath:"},
    {"subpathsOfDirectoryAtPath:error:", SP_REPLACE, 0, -1, "s32_subpathsOfDirectoryAtPath:error:"},
    {"enumeratorAtPath:", SP_REPLACE, 0, -1, "s32_enumeratorAtPath:"},
    {"contentsOfDirectoryAtURL:includingPropertiesForKeys:options:error:", SP_REPLACE, 0, -1,
     "s32_contentsOfDirectoryAtURL:includingPropertiesForKeys:options:error:"},
    {"enumeratorAtURL:includingPropertiesForKeys:options:errorHandler:", SP_REPLACE, 0, -1,
     "s32_enumeratorAtURL:includingPropertiesForKeys:options:errorHandler:"},
    {"attributesOfItemAtPath:error:", SP_REPLACE, 0, -1, "s32_attributesOfItemAtPath:error:"},
    {"fileAttributesAtPath:traverseLink:", SP_REPLACE, 0, -1, "s32_fileAttributesAtPath:traverseLink:"},
    {"destinationOfSymbolicLinkAtPath:error:", SP_REPLACE, 0, -1, "s32_destinationOfSymbolicLinkAtPath:error:"},
    {"pathContentOfSymbolicLinkAtPath:", SP_REPLACE, 0, -1, "s32_pathContentOfSymbolicLinkAtPath:"},
    {"stringByStandardizingPath", SP_REPLACE, 0, -1, "s32_stringByStandardizingPath"},
    {"stringByResolvingSymlinksInPath", SP_REPLACE, 0, -1, "s32_stringByResolvingSymlinksInPath"},
    {"URLByResolvingSymlinksInPath", SP_REPLACE, 0, -1, "s32_URLByResolvingSymlinksInPath"},
    {"pathsForResourcesOfType:inDirectory:", SP_REPLACE, 0, -1, "s32_pathsForResourcesOfType:inDirectory:"},
    {"pathsForResourcesOfType:inDirectory:forLocalization:", SP_REPLACE, 0, -1,
     "s32_pathsForResourcesOfType:inDirectory:forLocalization:"},
    {"URLsForResourcesWithExtension:subdirectory:", SP_REPLACE, 0, -1, "s32_URLsForResourcesWithExtension:subdirectory:"},
    {"URLsForResourcesWithExtension:subdirectory:localization:", SP_REPLACE, 0, -1,
     "s32_URLsForResourcesWithExtension:subdirectory:localization:"},
    {"URLsForResourcesWithExtension:subdirectory:inBundleWithURL:", SP_REPLACE, 0, -1,
     "s32_URLsForResourcesWithExtension:subdirectory:inBundleWithURL:"},
    {"arguments", SP_REPLACE, 0, -1, "s32_guestArguments"},
    {"dataWithBytesNoCopy:length:", SP_REPLACE, 0, -1, "s32_guestNoCopy:length:"},
    {"dataWithBytesNoCopy:length:freeWhenDone:", SP_REPLACE, 0, -1, "s32_guestNoCopy:length:free:"},
    {"initWithBytesNoCopy:length:", SP_REPLACE, 0, -1, "s32_guestInitNoCopy:length:"},
    {"initWithBytesNoCopy:length:freeWhenDone:", SP_REPLACE, 0, -1, "s32_guestInitNoCopy:length:free:"},
    {"initWithBytesNoCopy:length:encoding:freeWhenDone:", SP_REPLACE, 0, -1, "s32_guestInitNoCopy:length:encoding:free:"},
    {"initWithCharactersNoCopy:length:freeWhenDone:", SP_REPLACE, 0, -1, "s32_guestInitCharacters:length:free:"},
    {"initWithCStringNoCopy:length:freeWhenDone:", SP_REPLACE, 0, -1, "s32_guestInitCString:length:free:"},
    {"operatingSystemVersionString", SP_REPLACE, 0, -1, "s32_guestSystemVersion"},
    {"initWithRequest:delegate:", SP_REPLACE, 0, -1, "s32_guestInitWithRequest:delegate:"},
    {"initWithResumeData:delegate:path:", SP_REPLACE, 0, -1, "s32_guestInitWithResumeData:delegate:path:"},
    {"cancel", SP_REPLACE, 0, -1, "s32_guestCancel"},
    {"launch", SP_REPLACE, 0, -1, "s32_launch"},
    {"launchedTaskWithLaunchPath:arguments:", SP_REPLACE, 0, -1, "s32_launchedTaskWithLaunchPath:arguments:"},
    {"launchApplication:", SP_REPLACE, 0, -1, "s32_launchApplication:"},
    {"launchApplication:showIcon:autolaunch:", SP_REPLACE, 0, -1, "s32_launchApplication:showIcon:autolaunch:"},
    {"launchApplicationAtURL:options:configuration:error:", SP_REPLACE, 0, -1,
     "s32_launchApplicationAtURL:options:configuration:error:"},
    {"openFile:", SP_REPLACE, 0, -1, "s32_openFile:"},
    {"openFile:withApplication:", SP_REPLACE, 0, -1, "s32_openFile:withApplication:"},
    {"openURL:", SP_REPLACE, 0, -1, "s32_openURL:"},
    {"respondsToSelector:", SP_RESPONDS, 0, -1, NULL},
    {"instancesRespondToSelector:", SP_RESPONDS, 0, -1, NULL},
    {"standardUserDefaults", SP_REPLACE, 0, -1, "s32_standardUserDefaults"},
    {"initWithAttributes:", SP_REPLACE, 0, -1, "s32_guestInitWithAttributes:"},
    {"setView:", SP_REPLACE, 0, -1, "s32_guestSetView:"},
    {"setCell:", SP_REPLACE, 0, -1, "s32_setCell:"},
    {"CGLPBufferObj", SP_REPLACE, 0, -1, "s32_guestPBuffer"},
    {"initWithCGLPBufferObj:", SP_REPLACE, 0, -1, "s32_guestInitWithPBuffer:"},
    {"createTexture:fromView:internalFormat:", SP_REPLACE, 0, -1, "s32_guestCreateTexture:fromView:internalFormat:"},
    {"mouseLocation", SP_REPLACE, 0, -1, "s32_guestMouseLocation"},
    {"deltaX", SP_REPLACE, 0, -1, "s32_guestDeltaX"},
    {"mainScreen", SP_MODE, 0, -1, "s32_modeMainScreen"},
    {"frame", SP_MODE, 0, -1, "s32_modeFrame"},
    {"visibleFrame", SP_MODE, 0, -1, "s32_modeVisibleFrame"},
    {"deviceDescription", SP_MODE, 0, -1, "s32_modeDeviceDescription"},
    {"window", SP_MODE, 0, -1, "s32_modeWindow"},
    {"locationInWindow", SP_MODE, 0, -1, "s32_modeLocationInWindow"},
    {"convertBaseToScreen:", SP_MODE, 0, -1, "s32_modeConvertBaseToScreen:"},
    {"convertScreenToBase:", SP_MODE, 0, -1, "s32_modeConvertScreenToBase:"},
    {"convertRectToScreen:", SP_MODE, 0, -1, "s32_modeConvertRectToScreen:"},
    {"convertRectFromScreen:", SP_MODE, 0, -1, "s32_modeConvertRectFromScreen:"},
    {"backingScaleFactor", SP_MODE, 0, -1, "s32_modeBackingScaleFactor"},
    {"mouseLocationOutsideOfEventStream", SP_MODE, 0, -1, "s32_modeMouseLocation"},
    {"convertPoint:fromView:", SP_MODE, 0, -1, "s32_modeConvertPoint:fromView:"},
    {"convertPoint:toView:", SP_MODE, 0, -1, "s32_modeConvertPoint:toView:"},
    {"convertSize:fromView:", SP_MODE, 0, -1, "s32_modeConvertSize:fromView:"},
    {"convertSize:toView:", SP_MODE, 0, -1, "s32_modeConvertSize:toView:"},
    {"convertRect:fromView:", SP_MODE, 0, -1, "s32_modeConvertRect:fromView:"},
    {"convertRect:toView:", SP_MODE, 0, -1, "s32_modeConvertRect:toView:"},
    {"convertPointToBase:", SP_REPLACE, 0, -1, "s32_guestConvertPointToBase:"},
    {"convertPointFromBase:", SP_REPLACE, 0, -1, "s32_guestConvertPointFromBase:"},
    {"convertPointToBacking:", SP_MODE, 0, -1, "s32_modeConvertPointToBacking:"},
    {"convertPointFromBacking:", SP_MODE, 0, -1, "s32_modeConvertPointFromBacking:"},
    {"convertSizeToBase:", SP_REPLACE, 0, -1, "s32_guestConvertSizeToBase:"},
    {"convertSizeFromBase:", SP_REPLACE, 0, -1, "s32_guestConvertSizeFromBase:"},
    {"convertSizeToBacking:", SP_MODE, 0, -1, "s32_modeConvertSizeToBacking:"},
    {"convertSizeFromBacking:", SP_MODE, 0, -1, "s32_modeConvertSizeFromBacking:"},
    {"convertRectToBase:", SP_REPLACE, 0, -1, "s32_guestConvertRectToBase:"},
    {"convertRectFromBase:", SP_REPLACE, 0, -1, "s32_guestConvertRectFromBase:"},
    {"convertRectToBacking:", SP_MODE, 0, -1, "s32_modeConvertRectToBacking:"},
    {"convertRectFromBacking:", SP_MODE, 0, -1, "s32_modeConvertRectFromBacking:"},
    {"setFrame:display:", SP_PLACE, 0, -1, NULL},
    {"setFrame:display:animate:", SP_PLACE, 0, -1, NULL},
    {"setFrameOrigin:", SP_PLACE, 0, -1, NULL},
    {"setFrameTopLeftPoint:", SP_PLACE, 0, -1, NULL},
    {"initWithColorSyncProfile:", SP_REPLACE, 0, -1, "s32_guestInitWithColorSyncProfile:"},
    {"colorSyncProfile", SP_REPLACE, 0, -1, "s32_guestColorSyncProfile"},
    {"PMPrintSession", SP_REPLACE, 0, -1, "s32_guestPrintSession"},
    {"PMPageFormat", SP_REPLACE, 0, -1, "s32_guestPageFormat"},
    {"PMPrintSettings", SP_REPLACE, 0, -1, "s32_guestPrintSettings"},
    {"kernelsWithString:", SP_REPLACE, 0, -1, "s32_guestKernelsWithString:"},
    {"setFrame:", SP_GEOMETRY, 4, -1, NULL},
    {"setFrameSize:", SP_GEOMETRY, 2, -1, NULL},
    {"initWithFrame:", SP_GEOMETRY, 4, -1, NULL},
    {"initWithContentRect:styleMask:backing:defer:", SP_GEOMETRY, 4, -1, NULL},
    {"initWithContentRect:styleMask:backing:defer:screen:", SP_GEOMETRY, 4, -1, NULL},
    {"setBounds:", SP_GEOMETRY, 4, -1, NULL},
    {"setBoundsOrigin:", SP_GEOMETRY, 2, -1, NULL},
    {"setBoundsSize:", SP_GEOMETRY, 2, -1, NULL},
    {"setContentSize:", SP_PLACE, 0, -1, NULL},
    {"setStyleMask:", SP_PLACE, 0, -1, NULL},
    {"center", SP_PLACE, 0, -1, NULL},
    {"makeKeyAndOrderFront:", SP_PLACE_ORDER, 0, -1, NULL},
    {"orderFront:", SP_PLACE_ORDER, 0, -1, NULL},
    {"orderFrontRegardless", SP_PLACE_ORDER, 0, -1, NULL},
    {"orderWindow:relativeTo:", SP_PLACE_ORDER, 0, -1, NULL},
    {"isWritableFileAtPath:", SP_WRITES, 0, -1, NULL},
    {"createDirectoryAtPath:attributes:", SP_WRITES, 0, -1, NULL},
    {"createDirectoryAtPath:withIntermediateDirectories:attributes:error:", SP_WRITES, 0, -1, NULL},
    {"createFileAtPath:contents:attributes:", SP_WRITES, 0, -1, NULL},
    {"writeToFile:atomically:", SP_WRITES, 0, -1, NULL},
    {"writeToFile:options:error:", SP_WRITES, 0, -1, NULL},
    {"writeToFile:atomically:encoding:error:", SP_WRITES, 0, -1, NULL},
    {"fileExistsAtPath:", SP_PATH, 0, -1, NULL},
    {"fileExistsAtPath:isDirectory:", SP_PATH, 0, -1, NULL},
    {"isReadableFileAtPath:", SP_PATH, 0, -1, NULL},
    {"isExecutableFileAtPath:", SP_PATH, 0, -1, NULL},
    {"isDeletableFileAtPath:", SP_PATH, 0, -1, NULL},
    {"changeCurrentDirectoryPath:", SP_PATH, 0, -1, NULL},
    {"removeItemAtPath:error:", SP_PATH, 0, -1, NULL},
    {"removeItemAtURL:error:", SP_PATH, 0, -1, NULL},
    {"removeFileAtPath:handler:", SP_PATH, 0, -1, NULL},
    {"moveItemAtPath:toPath:error:", SP_PATH, 0, 1, NULL},
    {"moveItemAtURL:toURL:error:", SP_PATH, 0, 1, NULL},
    {"movePath:toPath:handler:", SP_PATH, 0, 1, NULL},
    {"linkItemAtPath:toPath:error:", SP_PATH, 0, 1, NULL},
    {"linkItemAtURL:toURL:error:", SP_PATH, 0, 1, NULL},
    {"linkPath:toPath:handler:", SP_PATH, 0, 1, NULL},
    {"copyItemAtPath:toPath:error:", SP_FILE, 0, 1, NULL},
    {"copyItemAtURL:toURL:error:", SP_FILE, 0, 1, NULL},
    {"copyPath:toPath:handler:", SP_FILE, 0, 1, NULL},
    {"contentsEqualAtPath:andPath:", SP_FILE, 0, 1, NULL},
    {"setAttributes:ofItemAtPath:error:", SP_PATH, 1, -1, NULL},
    {"changeFileAttributes:atPath:", SP_PATH, 1, -1, NULL},
    {"attributesOfFileSystemForPath:error:", SP_PATH, 0, -1, NULL},
    {"fileSystemAttributesAtPath:", SP_PATH, 0, -1, NULL},
    {"createSymbolicLinkAtPath:withDestinationPath:error:", SP_WRITES, 0, -1, NULL},
    {"createSymbolicLinkAtPath:pathContent:", SP_WRITES, 0, -1, NULL},
    {"createDirectoryAtURL:withIntermediateDirectories:attributes:error:", SP_WRITES, 0, -1, NULL},
    {"writeToURL:atomically:", SP_WRITES, 0, -1, NULL},
    {"writeToURL:options:error:", SP_WRITES, 0, -1, NULL},
    {"writeToURL:atomically:encoding:error:", SP_WRITES, 0, -1, NULL},
    {"archiveRootObject:toFile:", SP_WRITES, 1, -1, NULL},
    {"fileHandleForWritingAtPath:", SP_PATH, 0, -1, NULL},
    {"fileHandleForUpdatingAtPath:", SP_PATH, 0, -1, NULL},
    {"fileHandleForWritingToURL:error:", SP_PATH, 0, -1, NULL},
    {"fileHandleForUpdatingURL:error:", SP_PATH, 0, -1, NULL},
    {"initToFileAtPath:append:", SP_WRITES, 0, -1, NULL},
    {"outputStreamToFileAtPath:append:", SP_WRITES, 0, -1, NULL},
    {"initWithURL:append:", SP_WRITES, 0, -1, NULL},
    {"outputStreamWithURL:append:", SP_WRITES, 0, -1, NULL},
    {"unarchiveObjectWithFile:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfFile:byReference:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfURL:byReference:", SP_FILE, 0, -1, NULL},
    {"initByReferencingFile:", SP_FILE, 0, -1, NULL},
    {"isActive", SP_REPLACE, 0, -1, "s32_guestIsActive"},
    {"graphicsContextWithWindow:", SP_REPLACE, 0, -1, "s32_guestGraphicsContextWithWindow:"},
    {"graphicsContext", SP_REPLACE, 0, -1, "s32_guestGraphicsContext"},
    {"isDrawingToScreen", SP_REPLACE, 0, -1, "s32_guestIsDrawingToScreen"},
    {"flushGraphics", SP_REPLACE, 0, -1, "s32_guestFlushGraphics"},
    {"setNeedsDisplay:", SP_REDRAW, 0, -1, NULL},
    {"setNeedsDisplayInRect:", SP_REDRAW, 0, -1, NULL},
    {"display", SP_REDRAW, 0, -1, NULL},
    {"displayRect:", SP_REDRAW, 0, -1, NULL},
    {"displayIfNeeded", SP_DISPLAY, 0, -1, NULL},
    {"displayIfNeededInRect:", SP_DISPLAY, 0, -1, NULL},
    {"displayIfNeededIgnoringOpacity", SP_DISPLAY, 0, -1, NULL},
    {"displayIfNeededInRectIgnoringOpacity:", SP_DISPLAY, 0, -1, NULL},
    {"displayRectIgnoringOpacity:", SP_DISPLAY, 0, -1, NULL},
    {"setHidden:", SP_UNCOVER, 0, -1, NULL},
    {"removeFromSuperview", SP_UNCOVER, 0, -1, NULL},
    {"setContentView:", SP_UNCOVER, 0, -1, NULL},
    {"subviews", SP_REPLACE, 0, -1, "s32_guestSubviews"},
    {"flushWindow", SP_REPLACE, 0, -1, "s32_guestFlushWindow"},
    {"windowRef", SP_REPLACE, 0, -1, "s32_guestWindowRef"},
    {"initWithWindowRef:", SP_REPLACE, 0, -1, "s32_guestInitWithWindowRef:"},
    {"collectionBehavior", SP_REPLACE, 0, -1, "s32_guestCollectionBehavior"},
    {"delegate", SP_REPLACE, 0, -1, "s32_guestDelegate"},
    {"imageRepWithContentsOfFile:", SP_REPLACE, 0, -1, "s32_guestImageRepWithContentsOfFile:"},
    {"imageRepWithContentsOfURL:", SP_REPLACE, 0, -1, "s32_guestImageRepWithContentsOfURL:"},
    {"imageRepsWithContentsOfFile:", SP_REPLACE, 0, -1, "s32_guestImageRepsWithContentsOfFile:"},
    {"imageRepsWithContentsOfURL:", SP_REPLACE, 0, -1, "s32_guestImageRepsWithContentsOfURL:"},
    {"imageRepWithData:", SP_REPLACE, 0, -1, "s32_guestImageRepWithData:"},
    {"imageRepsWithData:", SP_REPLACE, 0, -1, "s32_guestImageRepsWithData:"},
    {"initWithData:", SP_REPLACE, 0, -1, "s32_guestInitWithData:"},
    {"initWithCGImage:", SP_REPLACE, 0, -1, "s32_guestInitWithCGImage:"},
    {"initWithFocusedViewRect:", SP_REPLACE, 0, -1, "s32_guestInitWithFocusedViewRect:"},
    {"lockFocus", SP_FOCUS, 0, -1, "s32_guestLockFocus"},
    {"unlockFocus", SP_FOCUS, 0, -1, "s32_guestUnlockFocus"},
    {"lockFocusIfCanDraw", SP_FOCUS, 0, -1, "s32_guestLockFocusIfCanDraw"},
    {"lockFocusFlipped:", SP_REPLACE, 0, -1, "s32_guestLockFocusFlipped:"},
    {"unarchiveObjectWithData:", SP_REPLACE, 0, -1, "s32_guestUnarchive:"},
    {"initForReadingWithData:", SP_REPLACE, 0, -1, "s32_guestInitForReading:"},
    {"TIFFRepresentation", SP_REPLACE, 0, -1, "s32_guestTIFFRepresentation"},
    {"CGImageForProposedRect:context:hints:", SP_REPLACE, 0, -1, "s32_guestCGImageForProposedRect:context:hints:"},
    {"representations", SP_REPLACE, 0, -1, "s32_guestRepresentations"},
    {"bestRepresentationForDevice:", SP_REPLACE, 0, -1, "s32_guestBestRepresentationForDevice:"},
    {"bestRepresentationForRect:context:hints:", SP_REPLACE, 0, -1, "s32_guestBestRepresentationForRect:context:hints:"},
    {"render:arguments:", SP_REPLACE, 0, -1, "s32_guestRenderAtTime:arguments:"},
    {"setValue:forInputKey:", SP_REPLACE, 0, -1, "s32_guestSetValue:forInputKey:"},
    {"loadCompositionFromFile:", SP_REPLACE, 0, -1, "s32_guestLoadCompositionFromFile:"},
    {"loadComposition:", SP_REPLACE, 0, -1, "s32_guestLoadComposition:"},
    {"unloadComposition", SP_REPLACE, 0, -1, "s32_guestUnloadComposition"},
    {"stopRendering", SP_REPLACE, 0, -1, "s32_guestStopRendering"},
    {"performSelector:", SP_PERFORM, 0, -1, NULL},
    {"performSelector:withObject:", SP_PERFORM, 1, -1, NULL},
    {"performSelector:withObject:withObject:", SP_PERFORM, 2, -1, NULL},
    {"getPixel:atX:y:", SP_PIXEL, 0, -1, NULL},
    {"setPixel:atX:y:", SP_PIXEL, 0, -1, NULL},
    {"sortedArrayUsingFunction:context:", SP_SORT_FUNCTION, 0, -1, NULL},
    {"sortedArrayUsingFunction:context:hint:", SP_SORT_FUNCTION, 0, -1, NULL},
    {"sortUsingFunction:context:", SP_SORT_FUNCTION, 0, -1, NULL},
    {"sortSubviewsUsingFunction:context:", SP_SORT_FUNCTION, 0, -1, NULL},
    {"addTrackingRect:owner:userData:assumeInside:", SP_REPLACE, 0, -1,
     "s32_guestAddTrackingRect:owner:userData:assumeInside:"},
    {"removeTrackingRect:", SP_REPLACE, 0, -1, "s32_guestRemoveTrackingRect:"},
    {"invalidateCursorRectsForView:", SP_REPLACE, 0, -1, "s32_guestInvalidateCursorRectsForView:"},
    {"setLayer:", SP_REPLACE, 0, -1, "s32_guestSetLayer:"},
    {"_recursiveDisplayRectIfNeededIgnoringOpacity:isVisibleRect:rectIsVisibleRectForView:topView:", SP_REPLACE, 0, -1,
     "s32_displayIfNeeded:isVisibleRect:rectIsVisibleRectForView:topView:"},
    {"_recursiveDisplayAllDirtyWithLockFocus:visRect:", SP_REPLACE, 0, -1, "s32_displayAllDirty:visRect:"},
    {"_drawRect:clip:", SP_REPLACE, 0, -1, "s32_drawRect:clip:"},
    {"needsDisplay", SP_REPLACE, 0, -1, "s32_guestNeedsDisplay"},
    {"_dirtyRect", SP_REPLACE, 0, -1, "s32_guestDirtyRect"},
    {"setGeometryFlipped:", SP_REPLACE, 0, -1, "s32_guestSetGeometryFlipped:"},
    {"isGeometryFlipped", SP_REPLACE, 0, -1, "s32_guestIsGeometryFlipped"},
    {"contentsAreFlipped", SP_REPLACE, 0, -1, "s32_guestContentsAreFlipped"},
    {"addToolTipRect:owner:userData:", SP_REPLACE, 0, -1, "s32_guestAddToolTipRect:owner:userData:"},
    {"removeToolTip:", SP_REPLACE, 0, -1, "s32_guestRemoveToolTip:"},
    {"nextEventMatchingMask:untilDate:inMode:dequeue:", SP_NEXT_EVENT, 1, -1, NULL},
    {"postEvent:atStart:", SP_POST_EVENT, 0, -1, NULL},
    {"contentView", SP_CONTENT_VIEW, 0, -1, NULL},
    {"isInFullScreenMode", SP_IN_FULL_SCREEN, 0, -1, NULL},
    {"dictionaryWithContentsOfFile:", SP_FILE, 0, -1, NULL},
    {"dictionaryWithContentsOfURL:", SP_FILE, 0, -1, NULL},
    {"arrayWithContentsOfFile:", SP_FILE, 0, -1, NULL},
    {"arrayWithContentsOfURL:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfFile:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfURL:", SP_FILE, 0, -1, NULL},
    {"dataWithContentsOfFile:", SP_FILE, 0, -1, NULL},
    {"dataWithContentsOfURL:", SP_FILE, 0, -1, NULL},
    {"dataWithContentsOfMappedFile:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfMappedFile:", SP_FILE, 0, -1, NULL},
    {"dataWithContentsOfFile:options:error:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfFile:options:error:", SP_FILE, 0, -1, NULL},
    {"dataWithContentsOfURL:options:error:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfURL:options:error:", SP_FILE, 0, -1, NULL},
    {"stringWithContentsOfFile:", SP_FILE, 0, -1, NULL},
    {"stringWithContentsOfURL:", SP_FILE, 0, -1, NULL},
    {"stringWithContentsOfFile:encoding:error:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfFile:encoding:error:", SP_FILE, 0, -1, NULL},
    {"stringWithContentsOfFile:usedEncoding:error:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfFile:usedEncoding:error:", SP_FILE, 0, -1, NULL},
    {"stringWithContentsOfURL:encoding:error:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfURL:encoding:error:", SP_FILE, 0, -1, NULL},
    {"stringWithContentsOfURL:usedEncoding:error:", SP_FILE, 0, -1, NULL},
    {"initWithContentsOfURL:usedEncoding:error:", SP_FILE, 0, -1, NULL},
    {"contentsAtPath:", SP_FILE, 0, -1, NULL},
    {"fileHandleForReadingAtPath:", SP_FILE, 0, -1, NULL},
    {"fileHandleForReadingFromURL:error:", SP_FILE, 0, -1, NULL},
    {"inputStreamWithFileAtPath:", SP_FILE, 0, -1, NULL},
    {"initWithFileAtPath:", SP_FILE, 0, -1, NULL},
    {"inputStreamWithURL:", SP_FILE, 0, -1, NULL},
    {"initWithURL:", SP_FILE, 0, -1, NULL},
    {"initWithColorsAndLocations:", SP_GRADIENT, 0, -1, NULL},
    {"beginEditing", SP_TEXT_EDITING, 1, -1, NULL},
    {"endEditing", SP_TEXT_EDITING, -1, -1, NULL},
    {"stringValue", SP_STRING_VALUE, 0, -1, NULL},
    {"objCType", SP_REPLACE, 0, -1, "s32_guestObjCType"},
    {"getValue:", SP_REPLACE, 0, -1, "s32_guestGetValue:"},
    {"valueWithBytes:objCType:", SP_REPLACE, 0, -1, "s32_guestValueWithBytes:objCType:"},
    {"value:withObjCType:", SP_REPLACE, 0, -1, "s32_guestValueWithBytes:objCType:"},
    {"initWithBytes:objCType:", SP_REPLACE, 0, -1, "s32_guestInitWithBytes:objCType:"},
    {"numberWithLong:", SP_REPLACE, 0, -1, "numberWithInt:"},
    {"numberWithInteger:", SP_REPLACE, 0, -1, "numberWithInt:"},
    {"initWithLong:", SP_REPLACE, 0, -1, "initWithInt:"},
    {"initWithInteger:", SP_REPLACE, 0, -1, "initWithInt:"},
    {"numberWithUnsignedLong:", SP_REPLACE, 0, -1, "numberWithUnsignedInt:"},
    {"getObjectValue:forString:errorDescription:", SP_REPLACE, 0, -1, "s32_guestGetObjectValue:forString:errorDescription:"},
    {"numberFromString:", SP_REPLACE, 0, -1, "s32_guestNumberFromString:"},
    {"dateFromString:", SP_REPLACE, 0, -1, "s32_guestDateFromString:"},
    {"getBytes:range:", SP_REPLACE, 0, -1, "s32_guestGetBytes:range:"},
    {"rangeOfString:options:range:", SP_REPLACE, 0, -1, "s32_guestRangeOfString:options:range:"},
    {"setPropertyList:forType:", SP_REPLACE, 0, -1, "s32_guestSetPropertyList:forType:"},
    {"descriptionWithLocale:", SP_REPLACE, 0, -1, "s32_guestDescriptionWithLocale:"},
    {"attributes", SP_REPLACE, 0, -1, "s32_guestAttributes"},
    {"imagePosition", SP_REPLACE, 0, -1, "s32_guestImagePosition"},
    {"formatterBehavior", SP_REPLACE, 0, -1, "s32_guestFormatterBehavior"},
    {"stringFromDate:", SP_REPLACE, 0, -1, "s32_guestStringFromDate:"},
    {"stringFromNumber:", SP_REPLACE, 0, -1, "s32_guestStringFromNumber:"},
    {"stringForObjectValue:", SP_REPLACE, 0, -1, "s32_guestStringForObjectValue:"},
    {"dateFormat", SP_REPLACE, 0, -1, "s32_guestDateFormat"},
    {"localizedStringFromDate:dateStyle:timeStyle:", SP_REPLACE, 0, -1, "s32_guestStringFromDate:dateStyle:timeStyle:"},
    {"localizedStringFromNumber:numberStyle:", SP_REPLACE, 0, -1, "s32_guestStringFromNumber:numberStyle:"},
    {"dateFormatFromTemplate:options:locale:", SP_REPLACE, 0, -1, "s32_guestFormatFromTemplate:options:locale:"},
    {"setNumberStyle:", SP_REPLACE, 0, -1, "s32_guestSetNumberStyle:"},
    {"initWithUnsignedLong:", SP_REPLACE, 0, -1, "initWithUnsignedInt:"},
    {"integerValue", SP_REPLACE, 0, -1, "s32_guestIntegerValue"},
    {"scanInteger:", SP_REPLACE, 0, -1, "scanInt:"},
    {"availableStringEncodings", SP_REPLACE, 0, -1, "s32_guestAvailableStringEncodings"},
    {"methodSignatureForSelector:", SP_REPLACE, 0, -1, "s32_guestMethodSignatureForSelector:"},
    {"instanceMethodSignatureForSelector:", SP_REPLACE, 0, -1, "s32_guestInstanceMethodSignatureForSelector:"},
    {"signatureWithObjCTypes:", SP_REPLACE, 0, -1, "s32_guestSignatureWithObjCTypes:"},
    {"getArgumentTypeAtIndex:", SP_REPLACE, 0, -1, "s32_guestArgumentType:"},
    {"methodReturnType", SP_REPLACE, 0, -1, "s32_guestReturnType"},
    {"methodReturnLength", SP_REPLACE, 0, -1, "s32_guestReturnLength"},
    {"frameLength", SP_REPLACE, 0, -1, "s32_guestFrameLength"},
    {"setArgument:atIndex:", SP_REPLACE, 0, -1, "s32_guestSetArgument:atIndex:"},
    {"getArgument:atIndex:", SP_REPLACE, 0, -1, "s32_guestGetArgument:atIndex:"},
    {"setReturnValue:", SP_REPLACE, 0, -1, "s32_guestSetReturnValue:"},
    {"getReturnValue:", SP_REPLACE, 0, -1, "s32_guestGetReturnValue:"},
    {"encodeValueOfObjCType:at:", SP_REPLACE, 0, -1, "s32_guestEncode:at:"},
    {"decodeValueOfObjCType:at:", SP_REPLACE, 0, -1, "s32_guestDecode:at:"},
    {"encodeArrayOfObjCType:count:at:", SP_REPLACE, 0, -1, "s32_guestEncodeArray:items:at:"},
    {"decodeArrayOfObjCType:count:at:", SP_REPLACE, 0, -1, "s32_guestDecodeArray:items:at:"},
    {"decodeBytesWithReturnedLength:", SP_REPLACE, 0, -1, "s32_guestDecodeBytes:"},
    {"decodeBytesForKey:returnedLength:", SP_REPLACE, 0, -1, "s32_guestDecodeBytesForKey:size:"},
    {"getRectsBeingDrawn:count:", SP_REPLACE, 0, -1, "s32_guestRectsBeingDrawn:number:"},
    {"getRectsExposedDuringLiveResize:count:", SP_REPLACE, 0, -1, "s32_guestRectsExposed:number:"},
    {"rectArrayForCharacterRange:withinSelectedCharacterRange:inTextContainer:rectCount:", SP_REPLACE, 0, -1, "s32_guestRectsForCharacters:selected:in:number:"},
    {"rectArrayForGlyphRange:withinSelectedGlyphRange:inTextContainer:rectCount:", SP_REPLACE, 0, -1, "s32_guestRectsForGlyphs:selected:in:number:"},
    {"getBitmapDataPlanes:", SP_REPLACE, 0, -1, "s32_guestDataPlanes:"},
    {"getTIFFCompressionTypes:count:", SP_REPLACE, 0, -1, "s32_guestTIFFCompressionTypes:number:"},
    {"initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bitmapFormat:bytesPerRow:bitsPerPixel:", SP_REPLACE, 0, -1, "s32_guestInitWithPlanes:wide:high:bits:samples:alpha:planar:space:format:row:pixel:"},
    {"initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bytesPerRow:bitsPerPixel:", SP_REPLACE, 0, -1, "s32_guestInitWithPlanes:wide:high:bits:samples:alpha:planar:space:row:pixel:"},
    {"supportedWindowDepths", SP_REPLACE, 0, -1, "s32_guestWindowDepths"},
    {"matrix", SP_REPLACE, 0, -1, "s32_guestMatrix"},
    {"components", SP_REPLACE, 0, -1, "s32_guestComponents"},
    {"lock", SP_LOCK, 0, -1, "tryLock"},
    {"lockWhenCondition:", SP_LOCK, 0, -1, "tryLockWhenCondition:"},
    {"unlock", SP_UNLOCK, 0, -1, NULL},
    {"unlockWithCondition:", SP_UNLOCK, 0, -1, NULL},
    {"sleepUntilDate:", SP_SLEEP, 0, -1, NULL},
    {"sleepForTimeInterval:", SP_SLEEP, 0, -1, NULL},
    {"wait", SP_CONDITION, 0, -1, NULL},
    {"waitUntilDate:", SP_CONDITION, 0, -1, NULL},
    {"signal", SP_SIGNAL, 0, -1, NULL},
    {"broadcast", SP_SIGNAL, 0, -1, NULL},
    {"waitUntilAllOperationsAreFinished", SP_OPERATIONS, 0, -1, NULL},
    {"waitUntilFinished", SP_OPERATIONS, 0, -1, NULL},
    {"encodeValuesOfObjCTypes:", SP_CODE_VALUES, 0, -1, NULL},
    {"decodeValuesOfObjCTypes:", SP_CODE_VALUES, 1, -1, NULL},
};

static struct umap special_by_sel;
static struct umap plans;

enum { SEND_SLOTS = 1024, SUPER_SLOTS = 256, PLAN_SLOTS = 512, SEL_SLOTS = 512 };

struct sel_entry {
    uint32_t raw;
    uint32_t canonical;
    SEL host;
};

struct send_entry {
    uint32_t cls;
    uint32_t sel;
    struct gmethod *method;
};

struct plan_entry {
    Class cls;
    SEL sel;
    struct plan *plan;
};

enum { FIND_SLOTS = 512, HOST_SLOTS = 512 };

struct host_entry {
    Class cls;
    uint32_t sel;
    struct gmethod *method;
};

struct thread_cache {
    uint32_t generation;
    struct send_entry send[SEND_SLOTS];
    struct send_entry super[SUPER_SLOTS];
    struct send_entry finds[FIND_SLOTS];
    struct host_entry hosts[HOST_SLOTS];
    struct plan_entry plans[PLAN_SLOTS];
    struct sel_entry sels[SEL_SLOTS];
    void *spare_frame;
};

static pthread_key_t thread_cache_key;
static int thread_cache_ready;

static void thread_cache_free(void *cache)
{
    struct thread_cache *t = cache;
    if (t) free(t->spare_frame);
    free(t);
}

static struct thread_cache *thread_cache(uint32_t generation)
{
    if (__builtin_expect(!thread_cache_ready, 0)) return NULL;
    struct thread_cache *t = pthread_getspecific(thread_cache_key);
    if (__builtin_expect(!t, 0)) {
        t = calloc(1, sizeof(*t));
        if (!t) return NULL;
        pthread_setspecific(thread_cache_key, t);
        t->generation = generation;
    } else if (t->generation != generation) {
        memset(t->send, 0, sizeof(t->send));
        memset(t->super, 0, sizeof(t->super));
        memset(t->finds, 0, sizeof(t->finds));
        memset(t->hosts, 0, sizeof(t->hosts));
        t->generation = generation;
    }
    return t;
}

static inline uint32_t send_slot(uint32_t cls, uint32_t sel, uint32_t slots)
{
    return ((cls * 0x9e3779b1u) ^ (sel * 0x85ebca6bu)) >> 16 & (slots - 1);
}

static uint32_t selector_pair_in(struct thread_cache *t, uint32_t raw, int *stable, SEL *host)
{
    struct sel_entry *e = t && raw ? &t->sels[(raw * 0x9e3779b1u) >> 23 & (SEL_SLOTS - 1)] : NULL;
    if (e && e->raw == raw) {
        *stable = 1;
        if (host) *host = e->host;
        return e->canonical;
    }
    uint32_t canonical = sel_canonical_stable(raw, stable);
    SEL h = canonical ? sel_host(canonical) : NULL;
    if (host) *host = h;
    if (e && *stable && h) {
        e->raw = raw;
        e->canonical = canonical;
        e->host = h;
    }
    return canonical;
}

static struct gmethod *find_cached(struct gclass *g, uint32_t gsel)
{
    if (!g || !gsel) return gclass_find(g, gsel);
    uint32_t generation = __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE);
    struct thread_cache *t = thread_cache(generation);
    if (!t) return gclass_find(g, gsel);
    struct send_entry *e = &t->finds[send_slot(g->addr, gsel, FIND_SLOTS)];
    if (e->cls == g->addr && e->sel == gsel) return e->method;
    struct gmethod *m = gclass_find(g, gsel);
    if (t->generation == generation && __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE) == generation) {
        e = &t->finds[send_slot(g->addr, gsel, FIND_SLOTS)];
        e->cls = g->addr;
        e->sel = gsel;
        e->method = m;
    }
    return m;
}

static inline uint32_t plan_slot(Class cls, SEL sel)
{
    uint64_t v = (uint64_t)(uintptr_t)cls * 0x9e3779b97f4a7c15ull ^ (uint64_t)(uintptr_t)(void *)sel * 0xc2b2ae3d27d4eb4full;
    return (uint32_t)(v >> 40) & (PLAN_SLOTS - 1);
}
static uint32_t forwarders[2];
static uint32_t super_forwarders[2];
static __thread Class pending_super;
static __thread id releasing;

/* An object of the program's that is on its way out. Once the last class has freed its memory, another thread may get the
   same address for a new object, so the address has to stop standing for this one's block before that, but not before the
   helpers associated with the object are gone: they may still name it. */
struct last_moment {
    id object;
    uint32_t block;
    int detached, over, users;
};

struct leaving {
    id object;
    uint32_t block;
    int detached, gone;
    struct last_moment *moment;
    struct leaving *outer;
};
static __thread struct leaving *leaving;

@interface S32LastWatcher : NSObject {
@public
    struct last_moment *moment;
}
@end

static void let_go(struct last_moment *m)
{
    if (!__atomic_sub_fetch(&m->users, 1, __ATOMIC_ACQ_REL)) free(m);
}

@implementation S32LastWatcher
- (void)dealloc
{
    s32_rlock_lock(&objc_lock);
    if (!moment->over) {
        moment->block = twin_detach(moment->object);
        moment->detached = 1;
    }
    s32_rlock_unlock(&objc_lock);
    let_go(moment);
    [super dealloc];
}
@end

/* what object_dispose does, with the block let go of in between */
void objc_dispose(id object)
{
    struct leaving *l = leaving && leaving->object == object && !leaving->gone && !leaving->detached ? leaving : NULL;
    objc_destructInstance(object);
    const uint32_t block = twin_detach(object);
    if (l) {
        l->block = block;
        l->detached = l->gone = 1;
    }
    free(object);
    if (!l && block) twin_free(block);
}

/* the block of an object whose watcher is gone already, for the helpers that go after it */
uint32_t objc_leaving_block(id object)
{
    for (const struct leaving *l = leaving; l; l = l->outer)
        if (l->object == object && !l->gone) return l->moment && l->moment->detached ? l->moment->block : 0;
    return 0;
}

/* before a host class's dealloc; 1 when that is done already */
static int leave(id object, IMP dealloc)
{
    enum { RELEASED_LAST = 1 << 16 }; /* OBJC_ASSOCIATION_SYSTEM_OBJECT since macOS 11, without effect before */
    static IMP last;
    static char key;
    struct leaving *l = leaving;
    if (!l || l->object != object || l->gone || l->moment) return 0;
    if (!last) last = class_getMethodImplementation([NSObject class], @selector(dealloc));
    if (dealloc == last) {
        objc_dispose(object);
        return 1;
    }
    l->moment = calloc(1, sizeof(*l->moment));
    if (!l->moment) return 0;
    *l->moment = (struct last_moment){.object = object, .users = 2};
    S32LastWatcher *watcher = [[S32LastWatcher alloc] init];
    watcher->moment = l->moment;
    objc_setAssociatedObject(object, &key, watcher, OBJC_ASSOCIATION_RETAIN_NONATOMIC | RELEASED_LAST);
    [watcher release];
    return 0;
}
static __thread id focus_bracket;
static pthread_mutex_t finished_lock = PTHREAD_MUTEX_INITIALIZER;
static struct umap finished;
static uint32_t class_forwarder(Class cls, SEL sel);
static uint32_t throw_trampoline;
static int objc_trace;

static const char *const double_words[] = {"interval", "time", "date", "delay", "double", "duration",
                                            "second", "uptime", "period", NULL};
static const char *const wide_words[] = {"longlong", "int64", "filesize", "datasize", "offsetinfile", "seektoendoffile",
                                          "seektofileoffset", "physicalmemory", NULL};

static int keyword_matches(const char *selector, int index, const char *const *words)
{
    const char *k = selector;
    for (int i = 0; i < index && k; ++i) {
        k = strchr(k, ':');
        if (k) ++k;
    }
    if (!k || !*k) return 0;
    char lower[128];
    size_t n = 0;
    while (k[n] && k[n] != ':' && n + 1 < sizeof(lower)) {
        lower[n] = (char)tolower((unsigned char)k[n]);
        ++n;
    }
    lower[n] = '\0';
    for (int w = 0; words[w]; ++w) {
        if (strstr(lower, words[w])) return 1;
    }
    return 0;
}

static int keyword_index(const char *selector, const char *word)
{
    const char *k = selector;
    size_t length = strlen(word);
    for (int index = 0; k && *k; ++index) {
        const char *colon = strchr(k, ':');
        size_t n = colon ? (size_t)(colon - k) : strlen(k);
        if (n >= length && !strncasecmp(k + n - length, word, length)) return index;
        k = colon ? colon + 1 : NULL;
    }
    return -1;
}

static int class_uses_time(Class cls)
{
    static Class date, timer;
    if (!date) {
        date = objc_getClass("NSDate");
        timer = objc_getClass("NSTimer");
    }
    if (class_isMetaClass(cls)) cls = objc_getClass(class_getName(cls));
    for (Class c = cls; c; c = class_getSuperclass(c)) {
        if (c == date || c == timer) return 1;
    }
    return 0;
}

static char *dup_type(const char *type)
{
    char buffer[1024];
    otype_copy(type, buffer, sizeof(buffer));
    return strdup(buffer);
}

/* one plain integer for each 32 bits of bit fields, which NSInvocation does not pack */
static void pack_bit_fields(char *types)
{
    char *out = types;
    unsigned bits = 0;
    for (const char *t = types; *t;) {
        if (*t == '"') {
            const char *end = strchr(t + 1, '"');
            while (end && t <= end) *out++ = *t++;
            if (end) continue;
        }
        if (*t != 'b' || !isdigit((unsigned char)t[1]) || (t > types && !strchr("}])0123456789{=IiCcSsQqfd*@#:?^", t[-1]))) {
            bits = 0;
            if (*t == '{' || *t == '(') while (*t && *t != '=' && *t != '}' && *t != ')') *out++ = *t++;
            if (*t) *out++ = *t++;
            continue;
        }
        char *end;
        unsigned width = (unsigned)strtoul(t + 1, &end, 10);
        if (!bits || bits + width > 32) {
            *out++ = 'I';
            bits = 0;
        }
        bits += width;
        t = end;
    }
    *out = '\0';
}

/* an array parameter is a pointer; NSInvocation would copy the array instead */
char *objc_callable_types(const char *types)
{
    const char *parts[48];
    int n = otype_method_args(types, parts, 48);
    char *out = calloc(1, 2 * strlen(types) + 1);
    for (int k = 0; k < n; ++k) {
        char part[1024];
        otype_copy(parts[k], part, sizeof(part));
        const char *t = otype_skip_qualifiers(part);
        if (strlen(part) > 900 && !strncmp(t, "^{", 2)) {
            size_t name = strcspn(t, "=}");
            memcpy(part + (t - part) + name, "}", 2);
        }
        size_t length = strlen(t);
        if (k && *t == '[' && length > 2 && t[length - 1] == ']') {
            part[t - part + length - 1] = '\0';
            strcat(out, "^");
            t += 1 + strspn(t + 1, "0123456789");
            strcat(out, t);
        } else {
            strcat(out, part);
        }
    }
    pack_bit_fields(out);
    return out;
}

static char *synth_type(const char *host, int wide, int dbl)
{
    char buffer[1024];
    otype_synthesize_guest(host, wide, dbl, buffer, sizeof(buffer));
    return strdup(buffer);
}

static int shared_type(const char *type)
{
    const char *t = otype_skip_qualifiers(type);
    if (!strncmp(t, "^{_CGLContextObject", 19)) return K_CGL_CONTEXT;
    if (!strncmp(t, "^{_CGLPixelFormatObject", 23)) return K_CGL_FORMAT;
    if (!strncmp(t, "^{OpaquePMPrintSession=", 23)) return K_PRINT + S32_PRINT_SESSION;
    if (!strncmp(t, "^{OpaquePMPageFormat=", 21)) return K_PRINT + S32_PRINT_FORMAT;
    if (!strncmp(t, "^{OpaquePMPrintSettings=", 24)) return K_PRINT + S32_PRINT_SETTINGS;
    if (!strncmp(t, "^{OpaquePMPrinter=", 18)) return K_PRINT + S32_PRINT_PRINTER;
    return 0;
}

static const char *const alignment_keywords[] = {"alignment", "setAlignment", "titleAlignment", "setTitleAlignment",
                                                  "setTextAlignment", "initWithTextAlignment", NULL};

static int alignment_class(Class cls)
{
    static const char *const names[] = {"NSParagraphStyle", "NSTextTab", "NSCell", "NSControl", "NSText",
                                        "NSAttributedString", NULL};
    static Class classes[8];
    static int ready;
    if (!ready) {
        for (int k = 0; names[k]; ++k) classes[k] = objc_getClass(names[k]);
        ready = 1;
    }
    if (!cls) return 0;
    if (class_isMetaClass(cls)) cls = objc_getClass(class_getName(cls));
    for (Class c = cls; c; c = class_getSuperclass(c))
        for (int k = 0; names[k]; ++k)
            if (c == classes[k]) return 1;
    return 0;
}

static int alignment_keyword(const char *selector, int index)
{
    const char *k = selector;
    for (int i = 0; i < index && k; ++i) {
        k = strchr(k, ':');
        if (k) ++k;
    }
    if (!k || !*k) return 0;
    size_t n = strcspn(k, ":");
    for (int w = 0; alignment_keywords[w]; ++w)
        if (strlen(alignment_keywords[w]) == n && !strncmp(k, alignment_keywords[w], n)) return 1;
    return 0;
}

static int alignment_value(Class cls, const char *selector, int index, const char *type)
{
    const char *t = otype_skip_qualifiers(type);
    if (!strchr("qQiIlL", *t) || t[1]) return 0;
    return alignment_keyword(selector, index) && alignment_class(cls);
}

static int64_t alignment_to_host(int64_t v)
{
    return v == 1 ? NSTextAlignmentRight : v == 2 ? NSTextAlignmentCenter : v;
}

static int64_t alignment_to_guest(int64_t v)
{
    return v == NSTextAlignmentRight ? 1 : v == NSTextAlignmentCenter ? 2 : v;
}

static int return_kind(const char *gtype, uint32_t gsize)
{
    const char *t = otype_skip_qualifiers(gtype);
    if (*t == 'v' || !*t) return R_VOID;
    if (otype_float_class(t)) return R_FLOAT;
    if (otype_is_struct(t)) return gsize == 1 || gsize == 2 || gsize == 4 || gsize == 8 ? R_STRUCT_REGS : R_STRUCT_MEM;
    return R_INT;
}

static int cf_pointer_type(const char *type);

static const char *recorded_widths(Class cls, const char *selector)
{
    size_t low = 0, high = sizeof(method_widths) / sizeof(method_widths[0]);
    while (low < high) {
        size_t middle = (low + high) / 2;
        if (strcmp(method_widths[middle].selector, selector) < 0) low = middle + 1;
        else high = middle;
    }
    const struct method_widths *first = &method_widths[low], *end = method_widths + sizeof(method_widths) / sizeof(method_widths[0]);
    if (first == end || strcmp(first->selector, selector)) return NULL;
    if (!first->cls) return first->widths;
    const char *others = NULL;
    for (Class k = cls; k; k = class_getSuperclass(k))
        for (const struct method_widths *w = first; w < end && !strcmp(w->selector, selector); ++w) {
            if (!w->cls) others = w->widths;
            else if (!strcmp(w->cls, class_getName(k))) return w->widths;
        }
    return others;
}

/* how many items a pointer argument covers when no integer argument says so */
enum { N_ONE, N_NUMBER, N_RANGE, N_FIXED, N_COUNT, N_LENGTH, N_COMPONENTS, N_DASH, N_POINTS, N_ITEMS_OF, N_INSERTIONS };

static const struct array_argument {
    const char *selector;
    int arg;
    int kind;
    int from;
    int out_only;
} array_arguments[] = {
    {"getObjects:", 0, N_COUNT, 0, 1},
    {"getObjects:range:", 0, N_RANGE, 1, 1},
    {"getObjects:andKeys:", 0, N_COUNT, 0, 1},
    {"getObjects:andKeys:", 1, N_COUNT, 0, 1},
    {"getIndexes:", 0, N_LENGTH, 0, 1},
    {"getIndexes:maxCount:inIndexRange:", 0, N_NUMBER, 1, 0},
    {"indexPathWithIndexes:length:", 0, N_NUMBER, 1, 0},
    {"initWithIndexes:length:", 0, N_NUMBER, 1, 0},
    {"removeObjectsFromIndices:numIndices:", 0, N_NUMBER, 1, 0},
    {"getComponents:", 0, N_COMPONENTS, 0, 1},
    {"getLineDash:count:phase:", 0, N_DASH, 0, 1},
    {"elementAtIndex:associatedPoints:", 1, N_POINTS, 0, 1},
    {"setAssociatedPoints:atIndex:", 0, N_POINTS, 1, 0},
    {"initWithColors:atLocations:colorSpace:", 1, N_ITEMS_OF, 0, 0},
    {"fontWithName:matrix:", 1, N_FIXED, 6, 0},
    {"positionsForCompositeSequence:numberOfGlyphs:pointArray:", 2, N_NUMBER, 1, 0},
    {"getAdvancements:forPackedGlyphs:length:", 0, N_NUMBER, 2, 0},
    {"setLocation:withAdvancements:forStartOfGlyphRange:", 1, N_RANGE, 2, 0},
    {"getGlyphsInRange:glyphs:characterIndexes:glyphInscriptions:elasticBits:", 2, N_RANGE, 0, 1},
    {"getGlyphsInRange:glyphs:characterIndexes:glyphInscriptions:elasticBits:", 3, N_RANGE, 0, 1},
    {"getGlyphsInRange:glyphs:characterIndexes:glyphInscriptions:elasticBits:bidiLevels:", 2, N_RANGE, 0, 1},
    {"getGlyphsInRange:glyphs:characterIndexes:glyphInscriptions:elasticBits:bidiLevels:", 3, N_RANGE, 0, 1},
    {"getLineFragmentInsertionPointsForCharacterAtIndex:alternatePositions:inDisplayOrder:positions:characterIndexes:", 3, N_INSERTIONS, 0, 1},
    {"getLineFragmentInsertionPointsForCharacterAtIndex:alternatePositions:inDisplayOrder:positions:characterIndexes:", 4, N_INSERTIONS, 0, 1},
};

static void find_array_count(struct parg *a, const char *selector, int arg)
{
    for (size_t k = 0; k < sizeof(array_arguments) / sizeof(array_arguments[0]); ++k) {
        const struct array_argument *r = &array_arguments[k];
        if (r->arg != arg || strcmp(r->selector, selector)) continue;
        a->count_arg = -1;
        a->count_kind = r->kind;
        a->count_from = r->from;
        a->out_only = r->out_only;
        return;
    }
}

/* the program's own types for a method of its own: synthesizing them from the host's guesses which doubles and long longs
   are CGFloats and NSIntegers, and inside a structure it cannot tell */
static void own_type(const char *const *parts, int n, int index, const char *htype, char **gtype)
{
    const char *h = otype_skip_qualifiers(htype);
    if (index >= n || !*h || (!otype_is_struct(h) && !strchr("dqQ", *h))) return;
    free(*gtype);
    *gtype = dup_type(parts[index]);
}

static int descends_from(Class cls, Class ancestor)
{
    while (cls && cls != ancestor) cls = class_getSuperclass(cls);
    return cls != Nil;
}

static struct plan *build_plan(Class cls, SEL sel, const char *types)
{
    const char *parts[48];
    char *htypes = objc_callable_types(types);
    int n = otype_method_args(htypes, parts, 48);
    if (n < 3) {
        free(htypes);
        return NULL;
    }
    struct plan *p = calloc(1, sizeof(*p));
    p->sel = sel;
    p->htypes = htypes;
    p->nargs = n - 3;
    p->args = calloc((size_t)(p->nargs ? p->nargs : 1), sizeof(*p->args));
    const char *name = sel_getName(sel);
    int time_class = class_uses_time(cls);
    const char *widths = recorded_widths(cls, name);
    if (widths && strlen(widths) != (size_t)p->nargs + 1) widths = NULL;
    int count_index = keyword_index(name, "count");
    struct gclass *g = gclass_for_host_class(cls);
    struct gmethod *own = g ? gclass_find(g, sel_guest(sel)) : NULL;
    const char *own_parts[48];
    int own_count = own && own->types ? otype_method_args(g2h(own->types), own_parts, 48) : 0;
    if (own_count != n) own_count = 0;
    uint32_t offset = 0;
    int fast = p->nargs <= 6;
    for (int i = 0; i < p->nargs; ++i) {
        struct parg *a = &p->args[i];
        a->htype = dup_type(parts[3 + i]);
        a->gtype = widths ? synth_type(a->htype, widths[i + 1] == 'w' ? OTYPE_EXACT : 0, 0)
                          : synth_type(a->htype, keyword_matches(name, i, wide_words),
                                       time_class || keyword_matches(name, i, double_words));
        own_type(own_parts, own_count, 3 + i, a->htype, &a->gtype);
        a->hsize = otype_size(a->htype, 0, NULL);
        a->gsize = otype_size(a->gtype, 1, NULL);
        a->goff = offset;
        offset += (a->gsize + 3) & ~3u;
        a->count_arg = -1;
        const char *h = otype_skip_qualifiers(a->htype);
        a->readonly = a->htype[0] == 'r';
        if (h[0] == '@' && h[1] == '?') a->kind = K_BLOCK;
        if (*h == '^' && h[1] != 'v' && h[1] != '?') {
            const char *g = otype_skip_qualifiers(a->gtype);
            a->hpointee = dup_type(h + 1);
            a->gpointee = dup_type(g + 1);
            a->pointee_hsize = otype_size(a->hpointee, 0, NULL);
            a->pointee_gsize = otype_size(a->gpointee, 1, NULL);
            if (a->pointee_hsize && otype_pair_differs(a->hpointee, a->gpointee)) {
                a->kind = K_POINTER_CONVERT;
                a->count_arg = count_index != i ? count_index : -1;
                find_array_count(a, name, i);
            } else if (h[1] == '{' && !a->pointee_hsize) {
                a->kind = K_OPAQUE;
            } else {
                a->kind = K_POINTER;
            }
        }
        if (shared_type(a->htype)) a->kind = shared_type(a->htype);
        if (alignment_value(cls, name, i, a->htype)) a->kind = K_TEXT_ALIGNMENT;
        if (!otype_integer_class(a->htype)) fast = 0;
        uint32_t leaf_size;
        if (!otype_single_leaf(a->htype, 0, &a->hleaf, &leaf_size) || leaf_size != a->hsize ||
            !otype_single_leaf(a->gtype, 1, &a->gleaf, &leaf_size) || leaf_size != a->gsize)
            a->hleaf = a->gleaf = 0;
        a->hcode = *otype_skip_qualifiers(a->htype);
    }
    for (int i = 0; i < p->nargs; ++i)
        if (p->args[i].count_arg >= 0 && (p->args[i].count_arg >= p->nargs || !otype_integer_class(p->args[p->args[i].count_arg].htype) ||
                                          strchr("^@#:*", *otype_skip_qualifiers(p->args[p->args[i].count_arg].htype))))
            p->args[i].count_arg = -1;
    p->ret.htype = dup_type(parts[0]);
    p->ret.gtype = widths ? synth_type(p->ret.htype, widths[0] == 'w' ? OTYPE_EXACT : 0, 0)
                          : synth_type(p->ret.htype, keyword_matches(name, 0, wide_words),
                                       time_class || keyword_matches(name, 0, double_words));
    own_type(own_parts, own_count, 0, p->ret.htype, &p->ret.gtype);
    p->ret.hsize = otype_size(p->ret.htype, 0, NULL);
    p->ret.gsize = otype_size(p->ret.gtype, 1, NULL);
    p->ret_kind = return_kind(p->ret.gtype, p->ret.gsize);
    p->ret_alignment = !strchr(name, ':') && alignment_value(cls, name, 0, p->ret.htype);
    p->ret_float = *otype_skip_qualifiers(p->ret.htype);
    p->ret_shared = shared_type(p->ret.htype);
    p->ret_cf = cf_pointer_type(p->ret.htype);
    uint32_t ret_leaf_size;
    if (!otype_single_leaf(p->ret.htype, 0, &p->ret_hleaf, &ret_leaf_size) || ret_leaf_size != p->ret.hsize ||
        !otype_single_leaf(p->ret.gtype, 1, &p->ret_gleaf, &ret_leaf_size) || ret_leaf_size != p->ret.gsize)
        p->ret_hleaf = p->ret_gleaf = 0;
    if (p->ret_kind != R_VOID && p->ret_kind != R_INT) fast = 0;
    p->fast = fast;
    int simple = fast && (p->ret_kind == R_VOID || (p->ret_hleaf && !p->ret_alignment && !p->ret_shared && !p->ret_cf));
    for (int i = 0; simple && i < p->nargs; ++i)
        simple = p->args[i].hleaf && (p->args[i].kind == K_VALUE || p->args[i].kind == K_POINTER);
    p->fresh = p->ret.htype[0] == '@' ? objc_defaults_for(cls, name) : NULL;
    p->adopt = p->ret.htype[0] == '@' ? objc_memory_for(cls, name) : NULL;
    p->simple = simple && !p->fresh && !p->adopt;
    p->guest_bytes = offset;
    p->changes_object = objc_has_variables(cls) && (p->ret_kind == R_VOID || !strncmp(name, "init", 4) || !strncmp(name, "make", 4));
    p->ui = s32_ui_rule(cls, sel);
    uint64_t v;
    if (umap_get(&special_by_sel, (uintptr_t)(void *)sel, &v)) {
        const struct special *s = &specials[v - 1];
        p->special = s->kind;
        p->special_arg = s->arg;
        p->special_arg2 = s->arg2;
        p->replacement = s->replacement ? sel_registerName(s->replacement) : NULL;
    }
    if ((sel == @selector(release) || sel == @selector(autorelease)) && descends_from(cls, [NSTimeZone class])) p->special = SP_KEPT;
    return p;
}

static struct plan *plan_lookup(Class cls, SEL sel, id target);

static struct plan *plan_for_in(struct thread_cache *t, Class cls, SEL sel, id target)
{
    struct plan_entry *e = t ? &t->plans[plan_slot(cls, sel)] : NULL;
    if (e && e->cls == cls && e->sel == sel && e->plan) return e->plan;
    struct plan *p = plan_lookup(cls, sel, target);
    if (p && t) {
        e = &t->plans[plan_slot(cls, sel)];
        e->cls = cls;
        e->sel = sel;
        e->plan = p;
    }
    return p;
}

static struct plan *plan_for(Class cls, SEL sel, id target)
{
    return plan_for_in(thread_cache(__atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE)), cls, sel, target);
}

static void shadow_outlet_setter(id self, SEL _cmd, id value);

static struct plan *plan_lookup(Class cls, SEL sel, id target)
{
    s32_rlock_lock(&objc_lock);
    uint64_t inner = 0, v = 0;
    if (umap_get(&plans, (uintptr_t)cls, &inner) && umap_get((struct umap *)(uintptr_t)inner, (uintptr_t)(void *)sel, &v)) {
        s32_rlock_unlock(&objc_lock);
        return (struct plan *)(uintptr_t)v;
    }
    s32_rlock_unlock(&objc_lock);
    const char *types = NULL;
    char built[1024];
    Method m = class_getInstanceMethod(cls, sel);
    if (m) types = method_getTypeEncoding(m);
    if (!types && target) {
        NSMethodSignature *signature = nil;
        @try {
            signature = [target methodSignatureForSelector:sel];
        } @catch (id e) {
            signature = nil;
        }
        if (signature) {
            size_t n = (size_t)snprintf(built, sizeof(built), "%s", [signature methodReturnType]);
            for (NSUInteger k = 0; k < [signature numberOfArguments] && n < sizeof(built); ++k) {
                n += (size_t)snprintf(built + n, sizeof(built) - n, "%s", [signature getArgumentTypeAtIndex:k]);
            }
            types = built;
        }
    }
    if (!types) return NULL;
    struct plan *p = build_plan(cls, sel, types);
    if (!p) return NULL;
    if (m && method_getImplementation(m) == (IMP)shadow_outlet_setter) p->special = SP_OUTLET;
    s32_rlock_lock(&objc_lock);
    if (!umap_get(&plans, (uintptr_t)cls, &inner)) {
        struct umap *created = calloc(1, sizeof(*created));
        inner = (uintptr_t)created;
        umap_put(&plans, (uintptr_t)cls, inner);
    }
    umap_put((struct umap *)(uintptr_t)inner, (uintptr_t)(void *)sel, (uintptr_t)p);
    s32_rlock_unlock(&objc_lock);
    return p;
}

static int core_graphics_class(Class cls)
{
    const char *name = class_getName(cls);
    return !strncmp(name, "CA", 2) || !strncmp(name, "CI", 2) || !strncmp(name, "IK", 2);
}

static struct gmethod *guest_method_for(id self, SEL sel, uint32_t *gself);

char *objc_method_types_for_signature(id self, Class cls, SEL sel)
{
    uint32_t gself = 0;
    struct gmethod *m = self && object_getClass(self) == cls ? guest_method_for(self, sel, &gself) : NULL;
    struct gclass *g = m ? NULL : gclass_for_host_class(cls);
    if (g) m = gclass_find(g, sel_guest(sel));
    if (m && m->types) return strdup(g2h(m->types));
    return objc_guest_method_types(cls, sel);
}

char *objc_guest_method_types(Class cls, SEL sel)
{
    struct plan *p = plan_for(cls, sel, nil);
    if (!p) return NULL;
    char text[4096], named[4096];
    size_t n = (size_t)snprintf(text, sizeof(text), "%s%u@0:4", p->ret.gtype, 8 + p->guest_bytes);
    for (int k = 0; k < p->nargs && n < sizeof(text); ++k)
        n += (size_t)snprintf(text + n, sizeof(text) - n, "%s%u", p->args[k].gtype, 8 + p->args[k].goff);
    if (core_graphics_class(cls)) return strdup(text);
    otype_old_struct_names(text, named, sizeof(named));
    return strdup(named);
}

static uint64_t host_code_word(char code, const void *buffer)
{
    switch (code) {
    case 'c': return (uint64_t)(int64_t) * (const int8_t *)buffer;
    case 'C': case 'B': return *(const uint8_t *)buffer;
    case 's': { int16_t v; memcpy(&v, buffer, 2); return (uint64_t)(int64_t)v; }
    case 'S': { uint16_t v; memcpy(&v, buffer, 2); return v; }
    case 'i': case 'l': { int32_t v; memcpy(&v, buffer, 4); return (uint64_t)(int64_t)v; }
    case 'I': case 'L': { uint32_t v; memcpy(&v, buffer, 4); return v; }
    default: { uint64_t v; memcpy(&v, buffer, 8); return v; }
    }
}

static uint64_t host_word(const char *htype, const void *buffer)
{
    return host_code_word(*otype_skip_qualifiers(htype), buffer);
}

void objc_throw_to_guest(struct gcall *c, id exception)
{
    if (!throw_trampoline) throw_trampoline = loader_lookup_global("_s32_objc_throw_eax");
    exception = objc_old_exception(exception);
    objc_note_exception(exception);
    if (!throw_trampoline) {
        fflush(stdout);
        fprintf(stderr, "*** Terminating app due to uncaught exception '%s', reason: '%s'\n",
                [exception isKindOfClass:[NSException class]] ? [[exception name] UTF8String] : object_getClassName(exception),
                [exception isKindOfClass:[NSException class]] ? [[exception reason] UTF8String] : "");
        abort();
    }
    [exception retain];
    c->eax = objc_to_guest(exception);
    c->edx = 0;
    c->fp = 0;
    c->pop = 0;
    c->ret = throw_trampoline;
    gw32(c->sp, throw_trampoline);
}

static IMP super_imp(Class start, SEL sel, const struct plan *p)
{
#if defined(__x86_64__)
    if (otype_is_struct(p->ret.htype) && p->ret.hsize > 16) return class_getMethodImplementation_stret(start, sel);
#else
    (void)p;
#endif
    return class_getMethodImplementation(start, sel);
}

static int cf_pointer_type(const char *type)
{
    const char *t = otype_skip_qualifiers(type);
    if (t[0] != '^' || t[1] != '{') return 0;
    return !strncmp(t + 2, "__CF", 4) || (!strncmp(t + 2, "CG", 2) && strncmp(t + 2, "CGL", 3) != 0) ||
           !strncmp(t + 2, "__CG", 4) || !strncmp(t + 2, "__CV", 4) || !strncmp(t + 2, "opaqueCM", 8) ||
           !strncmp(t + 2, "OpaqueCM", 8) || !strncmp(t + 2, "__IOSurface", 11) || !strncmp(t + 2, "__CT", 4);
}

static void return_to_guest(struct gcall *c, const struct plan *p, const void *hret, uint32_t hidden, int stret)
{
    uint8_t gbuf[64];
    memset(gbuf, 0, sizeof(gbuf));
    switch (p->ret_kind) {
    case R_VOID:
        break;
    case R_FLOAT: {
        double v;
        if (p->ret_float == 'f') {
            float f;
            memcpy(&f, hret, 4);
            v = f;
        } else if (p->ret_float == 'D') {
            long double ld;
            memcpy(&ld, hret, sizeof(ld));
            v = (double)ld;
        } else {
            memcpy(&v, hret, 8);
        }
        RD(c, v);
        break;
    }
    case R_INT:
    case R_STRUCT_REGS:
        if (p->ret_alignment) {
            int64_t host = 0;
            memcpy(&host, hret, p->ret.hsize < sizeof(host) ? p->ret.hsize : sizeof(host));
            int32_t v = (int32_t)alignment_to_guest(host);
            memcpy(gbuf, &v, 4);
        } else if (p->ret_shared) {
            void *host;
            memcpy(&host, hret, sizeof(host));
            uint32_t v = p->ret_shared > K_PRINT ? s32_print_object(p->ret_shared - K_PRINT, host)
                         : p->ret_shared == K_CGL_CONTEXT ? s32_cgl_guest_context(host) : s32_cgl_pf_guest(host);
            memcpy(gbuf, &v, 4);
        } else if (p->ret_cf) {
            id object;
            memcpy(&object, hret, sizeof(object));
            uint32_t v = objc_to_guest(object);
            memcpy(gbuf, &v, 4);
        } else if (p->ret_hleaf) {
            otype_leaf_h2g(p->ret_hleaf, hret, p->ret_gleaf, gbuf, p->ret.gsize);
        } else if (p->ret.gsize <= sizeof(gbuf)) {
            otype_h2g(p->ret.htype, hret, p->ret.gtype, gbuf);
        }
        if (stret && hidden) {
            memcpy(g2h(hidden), gbuf, p->ret.gsize);
        } else {
            memcpy(&c->eax, gbuf, 4);
            memcpy(&c->edx, gbuf + 4, 4);
        }
        break;
    case R_STRUCT_MEM:
        if (stret && hidden) {
            uint8_t *temp = malloc(p->ret.gsize + 16);
            otype_h2g(p->ret.htype, hret, p->ret.gtype, temp);
            memcpy(g2h(hidden), temp, p->ret.gsize);
            free(temp);
        }
        break;
    }
    if (stret) {
        c->eax = hidden;
        c->pop = 4;
    }
}

static NSString *escaped(NSString *text)
{
    return [text stringByReplacingOccurrencesOfString:@"%" withString:@"%%"];
}

static id format_locale(const struct plan *p, SEL sel, uint32_t args)
{
    if (sel == @selector(localizedStringWithFormat:)) return [NSLocale currentLocale];
    if (sel == @selector(initWithFormat:locale:) || sel == @selector(initWithFormat:locale:arguments:))
        return objc_from_guest(gr32(args + p->args[1].goff));
    return nil;
}

/* The values after a predicate's format, as objects. What stands in quotes there is text. A nil object can only be written out. */
static NSString *predicate_format(NSString *format, uint32_t va, NSMutableArray *values)
{
    NSMutableString *out = [NSMutableString string];
    unichar quote = 0;
    for (NSUInteger k = 0, n = format.length; k < n; ++k) {
        unichar ch = [format characterAtIndex:k];
        NSUInteger from = k;
        if (quote && ch == '\\' && k + 1 < n) ++k;
        else if (quote) quote = ch == quote ? 0 : quote;
        else if (ch == '"' || ch == '\'') quote = ch;
        else if (ch == '%' && k + 1 < n) {
            int wide = 0;
            unichar kind = [format characterAtIndex:++k];
            for (; k + 1 < n && kind < 128 && strchr("0123456789.+-# hlqLjzt", kind); kind = [format characterAtIndex:++k])
                wide += kind == 'q' || kind == 'j' ? 2 : kind == 'l';
            uint64_t bits = gr32(va);
            if (kind == '@' || kind == 'K') {
                id value = objc_from_guest((uint32_t)bits);
                va += 4;
                if (!value) {
                    [out appendString:@"nil"];
                    continue;
                }
                [values addObject:value];
            } else if (kind < 128 && strchr("diuxXocCp", kind)) {
                int is_signed = kind == 'd' || kind == 'i' || kind == 'c';
                if (wide > 1) bits |= (uint64_t)gr32(va + 4) << 32;
                va += wide > 1 ? 8 : 4;
                [values addObject:!is_signed ? [NSNumber numberWithUnsignedLongLong:bits]
                                             : [NSNumber numberWithLongLong:wide > 1 ? (int64_t)bits : (int32_t)bits]];
            } else if (kind < 128 && strchr("fFeEgGaA", kind)) {
                double value;
                bits |= (uint64_t)gr32(va + 4) << 32;
                memcpy(&value, &bits, sizeof(value));
                va += 8;
                [values addObject:[NSNumber numberWithDouble:value]];
            }
        }
        [out appendString:[format substringWithRange:NSMakeRange(from, k + 1 - from)]];
    }
    return format ? out : nil;
}

static NSString *format_guest(uint32_t format, uint32_t va_address, id locale)
{
    struct gva va = {va_address};
    CFStringRef s = s32_objc_create_string_with_format(format, &va, locale);
    return [(NSString *)s autorelease];
}

static uint32_t block_symbols[7];

static void resolve_block_symbols(void)
{
    if (block_symbols[0]) return;
    static const char *names[] = {"__NSConcreteStackBlock", "__NSConcreteMallocBlock", "__NSConcreteGlobalBlock",
                                  "__Block_copy", "__Block_release", "_s32_block_self", "_s32_block_retain"};
    for (int k = 6; k >= 0; --k) block_symbols[k] = loader_lookup_global(names[k]);
}

static int guest_block(uint32_t value)
{
    if (!value || handle_is(value) || !gmem_is_mapped(value, 20)) return 0;
    resolve_block_symbols();
    uint32_t isa = gr32(value);
    return isa && (isa == block_symbols[0] || isa == block_symbols[1] || isa == block_symbols[2]);
}

/* a block, an instance of one of the program's classes, a class or a constant string, as opposed to a host object in guest
   memory */
int objc_guest_owns(uint32_t value)
{
    if (!value || handle_is(value) || !gmem_is_mapped(value, 4)) return 0;
    return guest_block(value) || gclass_at(gr32(value)) || objc_class_host(value) || objc_const_string(value);
}

extern id objc_initWeak(id *location, id value);
extern id objc_loadWeakRetained(id *location);
extern void objc_destroyWeak(id *location);

@interface S32GuestBlock : NSObject {
@public
    uint32_t block;
    id host; /* weak: the block that this Mac got for it, which the program's block is again when it comes a second time */
    const void *shape;
}
@end

static struct umap holders;

@implementation S32GuestBlock
- (void)dealloc
{
    uint64_t v;
    s32_rlock_lock(&objc_lock);
    if (umap_get(&holders, block, &v) && v == (uintptr_t)self) umap_del(&holders, block);
    s32_rlock_unlock(&objc_lock);
    objc_destroyWeak(&host);
    if (block && block_symbols[4]) cpu_call(block_symbols[4], &block, 1);
    [super dealloc];
}
@end

/* A block's signature gives the types of what it takes. Both ways of calling need them: this Mac calls a program's
   block through a closure of libffi that has them, and a program calls one of this Mac's through a bridge. */
enum { BLOCK_ARGS = 24, BLOCK_WORDS = 96 };
enum { BLOCK_RET_WORD, BLOCK_RET_VOID, BLOCK_RET_FLOAT, BLOCK_RET_MEMORY, BLOCK_RET_SMALL };

struct block_shape {
    ffi_cif cif;
    void *code;                                         /* the closure */
    uint32_t descriptor;                                /* for a program */
    int count;                                          /* 0 is the result, 1 the block */
    int result;
    char *guest[BLOCK_ARGS], *host[BLOCK_ARGS];
    char *gpointee[BLOCK_ARGS], *hpointee[BLOCK_ARGS]; /* of a pointer whose target has to be converted */
    uint32_t gpointee_size[BLOCK_ARGS], hpointee_size[BLOCK_ARGS];
    uint32_t offset[BLOCK_ARGS], bytes;
    uint8_t maybe_wide[BLOCK_ARGS];                     /* an integer that may be a long here */
    uint8_t bytes_of_range[BLOCK_ARGS];                 /* const void *, with the NSRange that says how many bytes */
};

struct host_block_head {
    void *isa;
    int flags, reserved;
    void *invoke, *descriptor;
    S32GuestBlock *holder;
};

struct __attribute__((packed, aligned(4))) guest_block_head {
    uint32_t isa, flags, reserved, invoke, descriptor;
    uint64_t host, shape;
};

static struct smap guest_shapes, host_shapes;
static struct umap shape_codes;
static void *plain_invoke;
static uint32_t host_block_invoke, host_block_invoke_memory;

static ffi_type *ffi_for(const char **types);
static void block_called(ffi_cif *cif, void *ret, void **args, void *data);

static struct block_shape *make_shape(const char *signature, int from_guest)
{
    const char *parts[BLOCK_ARGS + 1];
    const int n = otype_method_args(signature, parts, BLOCK_ARGS + 1);
    if (n < 2 || n > BLOCK_ARGS) return NULL;
    struct block_shape *s = calloc(1, sizeof(*s));
    ffi_type **list = calloc((size_t)n, sizeof(*list)), *result = NULL;
    s->count = n;
#if defined(__arm64__)
    int registers = 8;
#else
    int registers = 6;
#endif
    for (int i = 0; i < n; ++i) {
        const size_t room = strlen(parts[i]) * 2 + 64;
        char *given = malloc(room), *other = malloc(room);
        otype_copy(otype_skip_qualifiers(parts[i]), given, room);
        if (from_guest) otype_host_from_guest(given, other, room);
        else otype_synthesize_guest(given, 0, 1, other, room); /* an integer of 64 bits is an NSInteger more often than not */
        s->guest[i] = from_guest ? given : other;
        s->host[i] = from_guest ? other : given;
        const char *at = s->host[i], kind = *s->host[i];
        ffi_type *type = kind == '[' ? &ffi_type_pointer : ffi_for(&at);
        const uint32_t size = type == &ffi_type_void ? 0 : otype_size(s->host[i], 0, NULL);
        if (!type) goto unknown;
        if (!i) {
            result = type;
            s->result = kind == 'v' ? BLOCK_RET_VOID : kind == 'f' || kind == 'd' || kind == 'D' ? BLOCK_RET_FLOAT : BLOCK_RET_WORD;
            if (from_guest && strchr("il", kind)) result = &ffi_type_sint64; /* an NSComparisonResult is a long here */
            if (kind == '{') {
                const uint32_t g = otype_size(s->guest[0], 1, NULL);
                s->result = g == 1 || g == 2 || g == 4 || g == 8 ? BLOCK_RET_SMALL : BLOCK_RET_MEMORY;
            }
            continue;
        }
        if (type->type == FFI_TYPE_STRUCT) registers -= size > 16 ? 1 : (int)(size + 7) / 8;
        else if (type->type != FFI_TYPE_FLOAT && type->type != FFI_TYPE_DOUBLE) --registers;
        if (from_guest && strchr("iIlL", kind) && registers >= 0) {
            s->maybe_wide[i] = 1;
            type = &ffi_type_uint64;
        }
        list[i - 1] = type;
        s->offset[i] = s->bytes;
        s->bytes += kind == '[' ? 4 : (otype_size(s->guest[i], 1, NULL) + 3) & ~3u;
        s->bytes_of_range[i] = !strncmp(parts[i], "r^v", 3) && i + 1 < n && !strncmp(otype_skip_qualifiers(parts[i + 1]), "{_NSRange=", 10);
        if (kind == '^' && s->host[i][1] != 'v' && s->host[i][1] != '?') {
            s->gpointee[i] = s->guest[i] + 1;
            s->hpointee[i] = s->host[i] + 1;
            s->gpointee_size[i] = otype_size(s->gpointee[i], 1, NULL);
            s->hpointee_size[i] = otype_size(s->hpointee[i], 0, NULL);
        }
    }
    if (s->bytes > 4 * (BLOCK_WORDS - 2) || ffi_prep_cif(&s->cif, FFI_DEFAULT_ABI, (unsigned)n - 1, result, list) != FFI_OK) goto unknown;
    if (from_guest) {
        ffi_closure *closure = ffi_closure_alloc(sizeof(*closure), &s->code);
        if (!closure || ffi_prep_closure_loc(closure, &s->cif, block_called, s, s->code) != FFI_OK) goto unknown;
        umap_put(&shape_codes, (uintptr_t)s->code, 1);
    }
    return s;
unknown:
    free(list);
    free(s);
    return NULL;
}

static struct block_shape *shape_for(const char *signature, int from_guest)
{
    static char none;
    struct smap *known = from_guest ? &guest_shapes : &host_shapes;
    s32_rlock_lock(&objc_lock);
    void *found = smap_get(known, signature);
    if (!found) {
        found = make_shape(signature, from_guest);
        smap_put(known, signature, found ? found : &none);
    }
    s32_rlock_unlock(&objc_lock);
    return found == &none ? NULL : found;
}

static void run_guest_block(const struct block_shape *s, uint32_t block, void **in, void *ret)
{
    uint32_t words[BLOCK_WORDS] = {0}, temps[BLOCK_ARGS] = {0}, hidden = 0;
    unsigned first = 0;
    if (s->result == BLOCK_RET_MEMORY) words[first++] = hidden = gcalloc(1, otype_size(s->guest[0], 1, NULL) + 16);
    uint8_t *to = (uint8_t *)&words[first];
    memcpy(to, &block, 4);
    for (int i = 2; i < s->count; ++i) {
        const void *value = in[i - 1];
        void *pointer = NULL;
        if (*s->host[i] == '^' || *s->host[i] == '*') memcpy(&pointer, value, sizeof(pointer));
        if (pointer && !h_in_guest(pointer) && (*s->host[i] == '*' || s->gpointee_size[i])) {
            if (*s->host[i] == '*') {
                temps[i] = gstrdup(pointer);
            } else {
                temps[i] = gcalloc(1, s->gpointee_size[i] + 8);
                otype_h2g(s->hpointee[i], pointer, s->gpointee[i], g2h(temps[i]));
            }
            memcpy(to + s->offset[i], &temps[i], 4);
        } else if (pointer && !h_in_guest(pointer) && s->bytes_of_range[i]) {
            NSRange range;
            memcpy(&range, in[i], sizeof(range));
            const uint32_t bytes = objc_guest_bytes(pointer, range.length);
            memcpy(to + s->offset[i], &bytes, 4);
        } else if (s->maybe_wide[i]) {
            uint64_t wide;
            memcpy(&wide, value, sizeof(wide));
            const uint32_t narrow = wide == INT64_MAX ? INT32_MAX : (uint32_t)wide;
            memcpy(to + s->offset[i], &narrow, 4);
        } else {
            otype_h2g(s->host[i], value, s->guest[i], to + s->offset[i]);
        }
    }
    const uint32_t function = gr32(block + 12);
    const unsigned count = first + s->bytes / 4;
    uint64_t word = 0;
    double number = 0;
    if (s->result == BLOCK_RET_FLOAT) number = cpu_call_fp(function, words, count);
    else word = cpu_call(function, words, count);
    for (int i = 2; i < s->count; ++i) {
        if (!temps[i]) continue;
        void *pointer;
        memcpy(&pointer, in[i - 1], sizeof(pointer));
        if (*s->host[i] == '^') {
            otype_g2h(s->gpointee[i], g2h(temps[i]), s->hpointee[i], pointer);
        } else {
            /* text, or the BOOL that ends an enumeration */
            const size_t length = strlen(pointer) + 1;
            if (memcmp(pointer, g2h(temps[i]), length)) memcpy(pointer, g2h(temps[i]), length);
        }
        gfree(temps[i]);
    }
    switch (s->result) {
    case BLOCK_RET_VOID: break;
    case BLOCK_RET_FLOAT:
        if (*s->host[0] == 'f') *(float *)ret = (float)number;
        else if (*s->host[0] == 'd') *(double *)ret = number;
        else *(long double *)ret = number;
        break;
    case BLOCK_RET_MEMORY: otype_g2h(s->guest[0], g2h(hidden), s->host[0], ret); break;
    case BLOCK_RET_SMALL: otype_g2h(s->guest[0], &word, s->host[0], ret); break;
    default: {
        uint64_t out = 0;
        otype_g2h(s->guest[0], &word, s->host[0], &out);
        *(uint64_t *)ret = host_word(s->host[0], &out);
    }
    }
    if (hidden) gfree(hidden);
}

static void block_called(ffi_cif *cif, void *ret, void **args, void *data)
{
    (void)cif;
    run_guest_block(data, (*(struct host_block_head **)args[0])->holder->block, args, ret);
}

static uintptr_t call_plain_block(S32GuestBlock *holder, const uintptr_t *in)
{
    uint32_t words[7] = {holder->block}, copies[6] = {0};
    uint8_t given[6][16];
    for (int i = 0; i < 6; ++i) {
        words[i + 1] = (uint32_t)in[i];
        if (in[i] < 0x100000000ull) continue;
        if (objc_is_object(in[i])) words[i + 1] = objc_to_guest((id)in[i]);
        else if (on_this_stack(in[i]) && on_this_stack(in[i] + sizeof(given[i]))) {
            /* such as the BOOL that ends an enumeration */
            memcpy(given[i], (const void *)in[i], sizeof(given[i]));
            words[i + 1] = copies[i] = gcalloc(1, sizeof(given[i]));
            memcpy(g2h(copies[i]), given[i], sizeof(given[i]));
        }
    }
    const int32_t result = (int32_t)cpu_call(gr32(holder->block + 12), words, 7);
    for (int i = 0; i < 6; ++i) {
        if (!copies[i]) continue;
        const uint8_t *now = g2h(copies[i]);
        if (now[0] != given[i][0] && !memcmp(now + 1, given[i] + 1, sizeof(given[i]) - 1)) *(uint8_t *)in[i] = now[0];
        gfree(copies[i]);
    }
    return (uintptr_t)(intptr_t)result;
}

/* a block of another kind may lie at the address by now: one of a library that was unloaded, or one the program built itself */
static id known_host_block(uint32_t block, const struct block_shape *shape, S32GuestBlock *otherwise)
{
    uint64_t v = 0;
    s32_rlock_lock(&objc_lock);
    umap_get(&holders, block, &v);
    S32GuestBlock *holder = (S32GuestBlock *)(uintptr_t)v;
    id known = holder && holder->shape == shape ? objc_loadWeakRetained(&holder->host) : nil;
    if (!known && otherwise) umap_put(&holders, block, (uintptr_t)otherwise);
    s32_rlock_unlock(&objc_lock);
    return [known autorelease];
}

id objc_host_block(uint32_t value)
{
    if (!guest_block(value) || !block_symbols[3]) return nil;
    const struct guest_block_head *head = g2h(value);
    if (host_block_invoke && (head->invoke == host_block_invoke || head->invoke == host_block_invoke_memory))
        return (id)(uintptr_t)head->host;
    uint32_t flags = gr32(value + 4), descriptor = gr32(value + 16), signature = 0;
    if ((flags & (1u << 30)) && descriptor) signature = gr32(descriptor + ((flags & (1u << 25)) ? 16 : 8));
    const struct block_shape *shape = signature ? shape_for(g2h(signature), 1) : NULL;
    id known = known_host_block(value, shape, nil);
    if (known) return known;
    S32GuestBlock *holder = [[S32GuestBlock alloc] init];
    holder->block = (uint32_t)cpu_call(block_symbols[3], &value, 1);
    holder->shape = shape;
    uintptr_t (^wrapper)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t) =
        ^uintptr_t(uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5) {
            const uintptr_t in[6] = {a0, a1, a2, a3, a4, a5};
            return call_plain_block(holder, in);
        };
    id copy = [[wrapper copy] autorelease];
    struct host_block_head *made = (struct host_block_head *)copy;
    __atomic_store_n(&plain_invoke, made->invoke, __ATOMIC_RELEASE);
    if (shape && made->holder == holder) made->invoke = shape->code;
    objc_initWeak(&holder->host, copy);
    known = known_host_block(holder->block, shape, holder);
    [holder release];
    return known ? known : copy;
}

static id host_block(uint32_t value)
{
    id block = objc_host_block(value);
    return block ? block : objc_from_guest(value);
}

static void host_block_called(struct gcall *c, unsigned first)
{
    const struct guest_block_head *head = g2h(A(c, first));
    const struct block_shape *s = (const struct block_shape *)(uintptr_t)head->shape;
    id block = (id)(uintptr_t)head->host;
    const uint8_t *from = (const uint8_t *)&c->args[first];
    void *values[BLOCK_ARGS], *temps[BLOCK_ARGS] = {0};
    uint64_t room[BLOCK_ARGS][2], *heap[BLOCK_ARGS] = {0};
    values[0] = &block;
    for (int i = 2; i < s->count; ++i) {
        const uint32_t size = otype_size(s->host[i], 0, NULL);
        values[i - 1] = size > sizeof(room[i]) ? (heap[i] = calloc(1, size)) : memset(room[i], 0, sizeof(room[i]));
        uint32_t pointer = 0;
        if (s->gpointee_size[i]) memcpy(&pointer, from + s->offset[i], 4);
        if (pointer && (s->gpointee_size[i] != s->hpointee_size[i] || *otype_skip_qualifiers(s->hpointee[i]) == '@')) {
            temps[i] = calloc(1, s->hpointee_size[i] + 16);
            otype_g2h(s->gpointee[i], g2h(pointer), s->hpointee[i], temps[i]);
            memcpy(values[i - 1], &temps[i], sizeof(temps[i]));
        } else if (*s->host[i] == '^' || *s->host[i] == '*') {
            memcpy(&pointer, from + s->offset[i], 4);
            void *host = pointer ? g2h(pointer) : NULL;
            memcpy(values[i - 1], &host, sizeof(host));
        } else {
            otype_g2h(s->guest[i], from + s->offset[i], s->host[i], values[i - 1]);
        }
    }
    const uint32_t result_size = s->result == BLOCK_RET_VOID ? 0 : otype_size(s->host[0], 0, NULL);
    void *result = calloc(1, result_size + 32);
    ffi_call((ffi_cif *)&s->cif, FFI_FN(((struct host_block_head *)block)->invoke), result, values);
    for (int i = 2; i < s->count; ++i) {
        if (temps[i]) otype_h2g(s->hpointee[i], temps[i], s->gpointee[i], g2h(gr32(h2g(from) + s->offset[i])));
        free(temps[i]);
        free(heap[i]);
    }
    uint64_t word = 0;
    switch (s->result) {
    case BLOCK_RET_VOID: break;
    case BLOCK_RET_FLOAT: RD(c, *s->host[0] == 'f' ? *(float *)result : *(double *)result); break;
    case BLOCK_RET_MEMORY:
        otype_h2g(s->host[0], result, s->guest[0], g2h(A(c, 0)));
        c->eax = A(c, 0);
        c->pop = 4;
        break;
    default:
        otype_h2g(s->host[0], result, s->guest[0], &word);
        c->eax = (uint32_t)word;
        c->edx = (uint32_t)(word >> 32);
        if (strchr("cs", *s->guest[0])) c->eax = *s->guest[0] == 'c' ? (uint32_t)(int8_t)word : (uint32_t)(int16_t)word;
    }
    free(result);
}

BRIDGE(b_host_block_invoke) { host_block_called(c, 0); }
BRIDGE(b_host_block_invoke_memory) { host_block_called(c, 1); }
BRIDGE(b_host_block_copy)
{
    struct guest_block_head *to = AP(c, 0);
    to->host = (uintptr_t)Block_copy((void *)(uintptr_t)to->host);
}
BRIDGE(b_host_block_dispose) { Block_release((void *)(uintptr_t)((struct guest_block_head *)AP(c, 0))->host); }

/* what a program gets for a block of this Mac's: its block where it was one of its, else one that calls the other */
uint32_t objc_block_to_guest(id object)
{
    static Class kinds[3];
    if (!kinds[2]) {
        kinds[0] = objc_getClass("__NSGlobalBlock__");
        kinds[1] = objc_getClass("__NSStackBlock__");
        kinds[2] = objc_getClass("__NSMallocBlock__");
    }
    const Class kind = object_getClass(object);
    if (kind != kinds[2] && kind != kinds[0] && kind != kinds[1]) return 0;
    const struct host_block_head *head = (const struct host_block_head *)object;
    uint64_t known;
    s32_rlock_lock(&objc_lock);
    const int ours = head->invoke == __atomic_load_n(&plain_invoke, __ATOMIC_ACQUIRE) || umap_get(&shape_codes, (uintptr_t)head->invoke, &known);
    s32_rlock_unlock(&objc_lock);
    if (ours) return head->holder->block;
    if (!(head->flags & (1 << 30)) || !head->descriptor) return 0;
    const char *signature = *(const char *const *)((const uint8_t *)head->descriptor + (head->flags & (1 << 25) ? 32 : 16));
    struct block_shape *shape = signature ? shape_for(signature, 0) : NULL;
    resolve_block_symbols();
    if (!shape || !block_symbols[3]) return 0;
    s32_rlock_lock(&objc_lock);
    if (!host_block_invoke) {
        host_block_invoke_memory = bridge_callback(b_host_block_invoke_memory, "block invoke");
        host_block_invoke = bridge_callback(b_host_block_invoke, "block invoke");
    }
    if (!shape->descriptor) {
        char types[1024] = "";
        for (int i = 0; i < shape->count; ++i) {
            char part[600];
            if (i) snprintf(part, sizeof(part), "%s%u", shape->guest[i], shape->offset[i]);
            else snprintf(part, sizeof(part), "%s%u", shape->guest[i], shape->bytes);
            strlcat(types, part, sizeof(types));
        }
        const uint32_t layout[5] = {0, sizeof(struct guest_block_head), bridge_callback(b_host_block_copy, "block copy"),
                                    bridge_callback(b_host_block_dispose, "block dispose"), gstrdup(types)};
        shape->descriptor = gmemdup(layout, sizeof(layout));
    }
    s32_rlock_unlock(&objc_lock);
    const int memory = shape->result == BLOCK_RET_MEMORY;
    const struct guest_block_head made = {block_symbols[0], 1u << 25 | 1u << 30 | (memory ? 1u << 29 : 0), 0,
                                          memory ? host_block_invoke_memory : host_block_invoke, shape->descriptor,
                                          (uintptr_t)object, (uintptr_t)shape};
    const uint32_t first = gmemdup(&made, sizeof(made));
    S32GuestBlock *keeper = [[S32GuestBlock alloc] init];
    keeper->block = (uint32_t)cpu_call(block_symbols[3], &first, 1);
    gfree(first);
    [keeper autorelease];
    return keeper->block;
}

static uint32_t items_covered(const struct plan *p, const struct parg *a, uint32_t args, id target)
{
    uint32_t other = a->count_from < p->nargs ? args + p->args[a->count_from].goff : 0;
    switch (a->count_kind) {
    case N_NUMBER: return gr32(other);
    case N_RANGE: return gr32(other + 4);
    case N_FIXED: return (uint32_t)a->count_from;
    case N_COUNT: return (uint32_t)[target count];
    case N_LENGTH: return (uint32_t)[(NSIndexPath *)target length];
    case N_COMPONENTS: return (uint32_t)[(NSColor *)target numberOfComponents];
    case N_DASH: {
        NSInteger count = 0;
        [(NSBezierPath *)target getLineDash:NULL count:&count phase:NULL];
        return (uint32_t)count;
    }
    case N_POINTS: return (int)[(NSBezierPath *)target elementAtIndex:(int)gr32(other)] == 2 ? 3 : 1;
    case N_ITEMS_OF: return (uint32_t)[objc_from_guest(gr32(other)) count];
    case N_INSERTIONS:
        return (uint32_t)[(NSLayoutManager *)target getLineFragmentInsertionPointsForCharacterAtIndex:gr32(args)
                                                                                  alternatePositions:gr8(args + 4)
                                                                                      inDisplayOrder:gr8(args + 8)
                                                                                           positions:NULL
                                                                                    characterIndexes:NULL];
    }
    uint32_t count = a->count_arg >= 0 ? gr32(args + p->args[a->count_arg].goff) : 1;
    return count ? count : 1;
}

/* What an out-parameter holds before the call may never have been set: the handle of an object that is gone reads as nil. */
static void drop_gone_object(const struct parg *a, uint32_t g, void *host)
{
    if (*a->hpointee == '@' && handle_object_gone(gr32(g))) memset(host, 0, a->pointee_hsize);
}

static int marshal_args(const struct plan *p, uint32_t args, uint8_t *arena, size_t *offsets, void **temps, uint32_t *counts, id target)
{
    size_t used = 0;
    for (int i = 0; i < p->nargs; ++i) {
        const struct parg *a = &p->args[i];
        offsets[i] = used;
        uint8_t *h = arena + used;
        used += (a->hsize + 15) & ~(size_t)15;
        if (used > 4096) return -1;
        memset(h, 0, a->hsize);
        temps[i] = NULL;
        if (a->kind == K_BLOCK) {
            id block = host_block(gr32(args + a->goff));
            memcpy(h, &block, sizeof(block));
            continue;
        }
        if (a->kind == K_TEXT_ALIGNMENT) {
            int64_t v = alignment_to_host((int32_t)gr32(args + a->goff));
            memcpy(h, &v, a->hsize < sizeof(v) ? a->hsize : sizeof(v));
            continue;
        }
        if (a->kind > K_PRINT) {
            void *host = s32_print_host_object(gr32(args + a->goff));
            memcpy(h, &host, sizeof(host));
            continue;
        }
        if (a->kind == K_CGL_CONTEXT || a->kind == K_CGL_FORMAT) {
            uint32_t g = gr32(args + a->goff);
            void *host = a->kind == K_CGL_CONTEXT ? (void *)s32_cgl_host_context(g)
                                                  : (void *)s32_cgl_pf_host(s32_cgl_pf_from_handle(g));
            memcpy(h, &host, sizeof(host));
            continue;
        }
        if (a->kind == K_OPAQUE) {
            uint32_t g = gr32(args + a->goff);
            const void *host = g ? objc_from_guest(g) : NULL;
            if (!host && g && !handle_is(g)) host = g2h(g);
            memcpy(h, &host, sizeof(host));
            continue;
        }
        if (a->kind == K_POINTER_CONVERT) {
            uint32_t g = gr32(args + a->goff);
            void *host = NULL;
            if (g && handle_is(g)) {
                host = handle_host(g);
            } else if (g) {
                uint32_t count = 0;
                @try {
                    count = items_covered(p, a, args, target);
                } @catch (id e) {
                    count = 0;
                }
                if (count > 1u << 20) count = 1u << 20;
                counts[i] = count;
                uint32_t items = count < 16 ? 16 : count;
                int compared = !a->readonly && !a->out_only;
                host = calloc(items, (size_t)a->pointee_hsize * (compared ? 2 : 1));
                for (uint32_t k = 0; k < count && !a->out_only; ++k) {
                    otype_g2h(a->gpointee, g2h(g + k * a->pointee_gsize), a->hpointee,
                              (uint8_t *)host + k * a->pointee_hsize);
                }
                if (count == 1 && compared) drop_gone_object(a, g, host);
                if (compared) memcpy((uint8_t *)host + (size_t)items * a->pointee_hsize, host, (size_t)count * a->pointee_hsize);
                temps[i] = host;
            }
            memcpy(h, &host, sizeof(host));
            continue;
        }
        if (a->hleaf) otype_leaf_g2h(a->gleaf, g2h(args + a->goff), a->hleaf, h, a->hsize);
        else otype_g2h(a->gtype, g2h(args + a->goff), a->htype, h);
    }
    return 0;
}

static int stands_for_nil(const struct parg *a, const void *host)
{
    return *a->hpointee == '@' && !*(void *const *)host;
}

static void unmarshal_args(const struct plan *p, uint32_t args, void **temps, const uint32_t *counts)
{
    for (int i = 0; i < p->nargs; ++i) {
        const struct parg *a = &p->args[i];
        if (!temps[i]) continue;
        if (!a->readonly) {
            uint32_t g = gr32(args + a->goff), size = a->pointee_hsize;
            const uint8_t *after = temps[i], *before = a->out_only ? NULL : after + (size_t)(counts[i] < 16 ? 16 : counts[i]) * size;
            for (uint32_t k = 0; k < counts[i]; ++k) {
                const uint8_t *item = after + (size_t)k * size;
                if (before && !memcmp(item, before + (size_t)k * size, size) && !stands_for_nil(a, item)) continue;
                otype_h2g(a->hpointee, item, a->gpointee, g2h(g + k * a->pointee_gsize));
            }
        }
        free(temps[i]);
    }
}

typedef uintptr_t (*int_msg)(void *, SEL, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);

static int invoke(const struct plan *p, id target, Class start, SEL sel, uint8_t *arena, size_t *offsets,
                  void *hret, id *exception)
{
    NSInvocation *volatile held = nil;
    int failed = 0;
    @try {
        if (p->fast) {
            uintptr_t w[6] = {0};
            for (int i = 0; i < p->nargs; ++i) w[i] = (uintptr_t)host_code_word(p->args[i].hcode, arena + offsets[i]);
            uintptr_t r;
            if (p->original) {
                r = ((int_msg)p->original)(target, sel, w[0], w[1], w[2], w[3], w[4], w[5]);
            } else if (start) {
                struct objc_super sup = {target, start};
                r = ((int_msg)objc_msgSendSuper)(&sup, sel, w[0], w[1], w[2], w[3], w[4], w[5]);
            } else {
                r = ((int_msg)objc_msgSend)(target, sel, w[0], w[1], w[2], w[3], w[4], w[5]);
            }
            memcpy(hret, &r, sizeof(r));
        } else {
            NSMethodSignature *signature;
            NSInvocation *invocation;
            @autoreleasepool { /* a thread of the program may never empty its own pool; what the method returns still goes there */
                signature = [NSMethodSignature signatureWithObjCTypes:p->htypes];
                held = invocation = [[NSInvocation invocationWithMethodSignature:signature] retain];
            }
            [invocation setTarget:target];
            [invocation setSelector:sel];
            for (int i = 0; i < p->nargs && (NSUInteger)(i + 2) < [signature numberOfArguments]; ++i) {
                [invocation setArgument:arena + offsets[i] atIndex:(NSInteger)i + 2];
            }
            if (p->original) [invocation invokeUsingIMP:p->original];
            else if (start) [invocation invokeUsingIMP:super_imp(start, sel, p)];
            else [invocation invoke];
            if ([signature methodReturnLength] && p->ret_kind != R_VOID) [invocation getReturnValue:hret];
        }
    } @catch (id e) {
        *exception = [[e retain] autorelease];
        failed = -1;
    }
    [held release];
    return failed;
}

static void call_host_simple(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                             uint32_t hidden, int stret)
{
    uintptr_t w[6] = {0};
    for (int i = 0; i < p->nargs; ++i) {
        const struct parg *a = &p->args[i];
        uint64_t h[2] = {0, 0};
        otype_leaf_g2h(a->gleaf, g2h(args + a->goff), a->hleaf, h, a->hsize);
        w[i] = (uintptr_t)host_code_word(a->hcode, h);
    }
    uintptr_t r = 0;
    id exception = nil;
    @try {
        if (p->original) {
            r = ((int_msg)p->original)(target, sel, w[0], w[1], w[2], w[3], w[4], w[5]);
        } else if (start) {
            struct objc_super sup = {target, start};
            r = ((int_msg)objc_msgSendSuper)(&sup, sel, w[0], w[1], w[2], w[3], w[4], w[5]);
        } else {
            r = ((int_msg)objc_msgSend)(target, sel, w[0], w[1], w[2], w[3], w[4], w[5]);
        }
    } @catch (id e) {
        exception = [[e retain] autorelease];
    }
    if (exception) {
        objc_throw_to_guest(c, exception);
        return;
    }
    objc_sync_app();
    if (p->ret_kind == R_VOID && !stret) return;
    if (p->ret_hleaf == '@' && p->ret_kind == R_INT && !stret && !h_in_guest((void *)r)) {
        c->eax = objc_to_guest((id)r);
        c->edx = 0;
        return;
    }
    uint64_t hret[8] = {r};
    return_to_guest(c, p, hret, hidden, stret);
}

static void call_host_general(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                              uint32_t hidden, int stret, NSString *format_override, id second) __attribute__((noinline));

static void call_host(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                      uint32_t hidden, int stret, NSString *format_override)
{
    s32_gl_changed();
    if (p->simple && !format_override) call_host_simple(c, p, target, start, sel, args, hidden, stret);
    else call_host_general(c, p, target, start, sel, args, hidden, stret, format_override, nil);
}

static void call_host_general(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                              uint32_t hidden, int stret, NSString *format_override, id second)
{
    uint8_t arena[4096] __attribute__((aligned(16)));
    size_t offsets[48];
    void *temps[48];
    uint32_t counts[48];
    uint8_t hret_inline[64] __attribute__((aligned(16)));
    void *hret = p->ret.hsize > sizeof(hret_inline) ? calloc(1, p->ret.hsize + 16) : hret_inline;
    memset(hret_inline, 0, sizeof(hret_inline));
    if (p->nargs > 48 || marshal_args(p, args, arena, offsets, temps, counts, target) != 0) {
        s32_warn("objc: cannot marshal the arguments of %s", sel_getName(sel));
        return_to_guest(c, p, hret, hidden, stret);
        if (hret != hret_inline) free(hret);
        return;
    }
    if (format_override) memcpy(arena + offsets[p->special_arg], &format_override, sizeof(format_override));
    if (second) memcpy(arena + offsets[p->special_arg2], &second, sizeof(second));
    id exception = nil;
    invoke(p, target, start, sel, arena, offsets, hret, &exception);
    unmarshal_args(p, args, temps, counts);
    if (exception) {
        objc_throw_to_guest(c, exception);
    } else {
        objc_sync_app();
        if (p->fresh && *(id *)hret) p->fresh(*(id *)hret);
        if (p->adopt) *(id *)hret = p->adopt(*(id *)hret);
        return_to_guest(c, p, hret, hidden, stret);
    }
    if (hret != hret_inline) free(hret);
}

struct enum_state {
    NSFastEnumerationState host;
    uint32_t items;
    uint32_t capacity;
    uint32_t mutations;
};

static struct umap enum_states;

static void fast_enumeration(struct gcall *c, id target, uint32_t args)
{
    uint32_t gstate = gr32(args), length = gr32(args + 8);
    s32_rlock_lock(&objc_lock);
    uint64_t v = 0;
    struct enum_state *s = umap_get(&enum_states, gstate, &v) ? (struct enum_state *)(uintptr_t)v : NULL;
    if (!s) {
        s = calloc(1, sizeof(*s));
        s->mutations = gcalloc(1, 4);
        umap_put(&enum_states, gstate, (uintptr_t)s);
    }
    s32_rlock_unlock(&objc_lock);
    if (gr32(gstate) == 0) memset(&s->host, 0, sizeof(s->host));
    if (length == 0) length = 1;
    id *buffer = calloc(length, sizeof(id));
    NSUInteger n = 0;
    id exception = nil;
    @try {
        n = [target countByEnumeratingWithState:&s->host objects:buffer count:length];
    } @catch (id e) {
        exception = [[e retain] autorelease];
    }
    if (exception) {
        free(buffer);
        objc_throw_to_guest(c, exception);
        return;
    }
    if (n > s->capacity) {
        if (s->items) gfree(s->items);
        s->items = gcalloc((uint32_t)n, 4);
        s->capacity = (uint32_t)n;
    }
    for (NSUInteger k = 0; k < n; ++k) gw32(s->items + 4 * (uint32_t)k, objc_to_guest(s->host.itemsPtr[k]));
    gw32(gstate, s->host.state ? (uint32_t)s->host.state : 1);
    gw32(gstate + 4, s->items);
    gw32(s->mutations, s->host.mutationsPtr ? (uint32_t)*s->host.mutationsPtr : 0);
    gw32(gstate + 8, s->mutations);
    for (int k = 0; k < 5; ++k) gw32(gstate + 12 + 4 * k, (uint32_t)s->host.extra[k]);
    free(buffer);
    if (n == 0) {
        s32_rlock_lock(&objc_lock);
        umap_del(&enum_states, gstate);
        s32_rlock_unlock(&objc_lock);
        if (s->items) gfree(s->items);
        gfree(s->mutations);
        free(s);
    }
    R32(c, (uint32_t)n);
}

static int pointer_return(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                          uint32_t hidden, int stret)
{
    (void)p;
    (void)args;
    (void)hidden;
    (void)stret;
    void *pointer = NULL;
    size_t length = 0;
    id exception = nil;
    @try {
        struct objc_super sup = {target, start};
        pointer = p->original ? ((void *(*)(id, SEL))p->original)(target, sel)
                  : start ? ((void *(*)(struct objc_super *, SEL))objc_msgSendSuper)(&sup, sel)
                        : ((void *(*)(id, SEL))objc_msgSend)(target, sel);
        if (pointer && !h_in_guest(pointer)) {
            if (p->special == SP_BITMAP && [target respondsToSelector:@selector(bytesPerPlane)]) {
                NSInteger planes = [target isPlanar] ? [target numberOfPlanes] : 1;
                length = (size_t)[target bytesPerPlane] * (size_t)planes;
            } else if ([target respondsToSelector:@selector(length)]) {
                length = (size_t)[target length];
            }
        }
    } @catch (id e) {
        exception = [[e retain] autorelease];
    }
    if (exception) {
        objc_throw_to_guest(c, exception);
        return 1;
    }
    if (!pointer) R32(c, 0);
    else if (h_in_guest(pointer)) R32(c, h2g(pointer));
    else if (p->special == SP_BYTES && length && [target isKindOfClass:[NSData class]])
        R32(c, cf_guest_copy((CFTypeRef)target, CF_COPY_BYTES, pointer, (uint32_t)length));
    else if (p->special == SP_BYTES) R32(c, objc_guest_bytes(pointer, length));
    else if (p->special == SP_BITMAP && [target isKindOfClass:[NSBitmapImageRep class]]) R32(c, objc_bitmap_planes(target));
    else R32(c, objc_guest_mutable_bytes(pointer, length, target));
    return 1;
}

struct guest_sort {
    uint32_t function;
    uint32_t context;
};

enum { TEXT_EDITING_SLOTS = 16 };

static struct {
    id storage;
    int depth;
} text_editing_slots[TEXT_EDITING_SLOTS];
static unsigned text_editing_count;
static pthread_mutex_t text_editing_lock = PTHREAD_MUTEX_INITIALIZER;

static void note_text_editing(id storage, int delta)
{
    pthread_mutex_lock(&text_editing_lock);
    int k, free_slot = -1;
    for (k = 0; k < TEXT_EDITING_SLOTS && text_editing_slots[k].storage != storage; ++k)
        if (!text_editing_slots[k].storage && free_slot < 0) free_slot = k;
    if (k == TEXT_EDITING_SLOTS && delta > 0 && free_slot >= 0) {
        k = free_slot;
        text_editing_slots[k].storage = storage;
        text_editing_slots[k].depth = 0;
        ++text_editing_count;
    }
    if (k < TEXT_EDITING_SLOTS) {
        text_editing_slots[k].depth += delta;
        if (text_editing_slots[k].depth <= 0) {
            text_editing_slots[k].storage = nil;
            --text_editing_count;
        }
    }
    pthread_mutex_unlock(&text_editing_lock);
}

static int text_editing(id storage)
{
    pthread_mutex_lock(&text_editing_lock);
    int found = 0;
    for (int k = 0; k < TEXT_EDITING_SLOTS && !found; ++k) found = storage && text_editing_slots[k].storage == storage;
    pthread_mutex_unlock(&text_editing_lock);
    return found;
}

static NSInteger guest_compare(id a, id b, void *info)
{
    struct guest_sort *s = info;
    uint32_t args[3] = {objc_to_guest(a), objc_to_guest(b), s->context};
    return (NSInteger)(int32_t)(uint32_t)cpu_call(s->function, args, 3);
}

typedef const char *(*path_map)(const char *path);

static id system_file_argument(id value, path_map map)
{
    if ([value isKindOfClass:[NSURL class]]) {
        if (![(NSURL *)value isFileURL]) return nil;
        NSString *mapped = system_file_argument([(NSURL *)value path], map);
        return mapped ? [NSURL fileURLWithPath:mapped] : nil;
    }
    if (![value isKindOfClass:[NSString class]]) return nil;
    const char *path = [(NSString *)value fileSystemRepresentation];
    const char *mapped = path ? map(path) : NULL;
    return mapped && mapped != path ? [NSString stringWithUTF8String:mapped] : nil;
}

/* AppKit used to let any thread change a window; now it raises or traps */
static int is_window(id target)
{
    static Class window_class;
    if (!window_class) window_class = [NSWindow class];
    return !object_isClass(target) && [target isKindOfClass:window_class];
}

/* The main thread may itself be waiting for this one, so a call without a result stays with it after a while, and sooner
   each time that happens. */
static _Atomic int left_to_main, patience = 1000;
static __thread int left_here;

/* A main thread that is only busy does not take more than a quarter of this one's time with calls that need no answer. */
static __thread int64_t credit = NSEC_PER_SEC;
static __thread uint64_t counted;

static uint64_t may_wait(void)
{
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (counted) credit += (int64_t)(now - counted) / 4;
    if (credit > (int64_t)NSEC_PER_SEC) credit = NSEC_PER_SEC;
    counted = now;
    return credit > (int64_t)NSEC_PER_MSEC ? (uint64_t)credit : NSEC_PER_MSEC;
}

static void has_waited(void)
{
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    credit -= (int64_t)(now - counted);
    if (credit < 0) credit = 0;
    counted = now;
}

/* An answer is worth a second, and half as long after each one that did not come. */
static int asks_main(void (^question)(void))
{
    static __thread uint64_t limit = NSEC_PER_SEC;
    int answered = s32_main_try(question, limit);
    if (answered) limit = NSEC_PER_SEC;
    else if (limit > NSEC_PER_MSEC) limit /= 2;
    return answered;
}

/* setLevel: with the level that the window has, and the like: some games do that for every picture */
static int is_set_already(const struct plan *p, id target, SEL sel, uint32_t args)
{
    Class kind = [target isKindOfClass:[NSMenuItem class]] ? [NSMenuItem class] : [NSWindow class];
    if (![target isKindOfClass:kind]) return 0;
    const char *name = sel_getName(sel);
    size_t length = strlen(name);
    char getter[64];
    if (strncmp(name, "set", 3) || p->nargs != 1 || length < 5 || length > 60) return 0;
    const struct parg *a = &p->args[0];
    if (a->kind != K_VALUE || !a->hleaf || !strchr("cCBsSiIlLqQ", a->hleaf)) return 0;
    for (int is = 0; is < 2; ++is) {
        snprintf(getter, sizeof(getter), "%s%c%.*s", is ? "is" : "", is ? name[3] : tolower(name[3]), (int)length - 5, name + 4);
        Method m = class_getInstanceMethod(kind, sel_registerName(getter));
        if (!m || method_getNumberOfArguments(m) != 2) continue;
        char type[8] = "";
        method_getReturnType(m, type, sizeof(type));
        if (type[0] != a->hleaf || type[1]) return 0;
        uint64_t wanted = 0, now = ((uint64_t (*)(id, SEL))method_getImplementation(m))(target, method_getName(m));
        otype_leaf_g2h(a->gleaf, g2h(args + a->goff), a->hleaf, &wanted, a->hsize);
        return !memcmp(&now, &wanted, a->hsize);
    }
    return 0;
}

static int resize_from_bottom(NSWindow *window, uint32_t args);

/* A window that fills the switched mode is shown over its picture: it goes back to where the program put it, gets the
   message there, and is placed again. */
static void call_in_mode(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                         uint32_t hidden, int stret)
{
    int orders = p->special == SP_PLACE_ORDER, content = sel == @selector(setContentView:);
    if (p->special == SP_REDRAW || p->special == SP_DISPLAY) s32_redraw_wanted(target);
    if (s32_display_lift() && (orders || p->special == SP_PLACE) && pthread_main_np() && is_window(target)) {
        if (orders) s32_mode_window_shows(target);
        else s32_mode_to_desktop(target, sel, g2h(args));
        if (s32_display_lift()) {
            if (sel != @selector(setContentSize:) || start || !resize_from_bottom(target, args)) call_host(c, p, target, start, sel, args, hidden, stret, nil);
            if (sel == @selector(center)) s32_mode_window_centered(target);
            s32_display_check_cover();
            return;
        }
    }
    if ((!orders && p->special != SP_PLACE && !content) || !s32_display_mode_switched() || !pthread_main_np() || !is_window(target)) {
        call_host(c, p, target, start, sel, args, hidden, stret, nil);
        if (orders) s32_display_check_cover();
        return;
    }
    if (orders) s32_mode_window_follow(target);
    else s32_mode_window_leave(target);
    if (content) s32_window_surface_uncover([target contentView], NULL);
    NSWindow *before = s32_mode_window_told(s32_display_whole() && !orders ? target : nil);
    call_host(c, p, target, start, sel, args, hidden, stret, nil);
    s32_mode_window_told(before);
    if (sel == @selector(center)) s32_mode_window_centered(target);
    s32_mode_window_follow(target);
    s32_mode_window_placed(target);
    if (orders) s32_display_check_cover();
}

/* The objects it answers with are to outlast the main thread's autorelease pool. */
static void call_there(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                       uint32_t hidden, int stret, NSMutableArray *answers)
{
    const uint32_t ret = c->ret;
    call_in_mode(c, p, target, start, sel, args, hidden, stret);
    if (c->ret != ret) return;
    id answer = *otype_skip_qualifiers(p->ret.htype) == '@' && c->eax ? objc_from_guest(c->eax) : nil;
    if (answer) [answers addObject:answer];
    for (int i = 0; i < p->nargs; ++i) {
        const struct parg *a = &p->args[i];
        uint32_t g = a->kind == K_POINTER_CONVERT && !a->readonly && *otype_skip_qualifiers(a->hpointee) == '@' ? gr32(args + a->goff) : 0;
        answer = g && !handle_is(g) && gr32(g) ? objc_from_guest(gr32(g)) : nil;
        if (answer) [answers addObject:answer];
    }
}

/* Nothing may keep an object that is in its dealloc, or name it later. */
static int is_going(id object)
{
    return object && !object_isClass(object) && class_respondsToSelector(object_getClass(object), @selector(allowsWeakReference)) &&
           ![object allowsWeakReference];
}

static id object_argument(const struct plan *p, int i, uint32_t args)
{
    return *otype_skip_qualifiers(p->args[i].htype) == '@' ? objc_from_guest(gr32(args + p->args[i].goff)) : nil;
}

static NSArray *items_one_by_one(NSMenu *menu)
{
    NSMutableArray *items = [NSMutableArray array];
    for (NSInteger k = 0; k < [menu numberOfItems]; ++k) [items addObject:[menu itemAtIndex:k]];
    return items;
}

/* The main thread is busy with something else, or waits for this one. A menu's answer does not depend on it. */
static void call_without_main(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                              uint32_t hidden, int stret)
{
    if ([target isKindOfClass:[NSMenu class]] && !is_going(target)) {
        const int adds = sel == @selector(addItemWithTitle:action:keyEquivalent:);
        if (sel == @selector(itemArray)) {
            R32(c, objc_to_guest(items_one_by_one(target)));
            return;
        }
        NSString *title = p->nargs >= 3 ? objc_from_guest(gr32(args)) : nil, *key = title ? objc_from_guest(gr32(args + 8)) : nil;
        if (key && (adds || sel == @selector(insertItemWithTitle:action:keyEquivalent:atIndex:))) {
            NSInteger at = adds ? -1 : (NSInteger)(int32_t)gr32(args + 12);
            NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:title action:sel_host(gr32(args + 4)) keyEquivalent:key] autorelease];
            ++left_to_main;
            left_here = 1;
            s32_main_later(^{
                @try {
                    if (at < 0) [(NSMenu *)target addItem:item];
                    else [(NSMenu *)target insertItem:item atIndex:at];
                } @catch (id exception) {
                    s32_warn("menu item \"%s\": %s", [[item title] UTF8String], [[exception description] UTF8String]);
                }
                --left_to_main;
            });
            R32(c, objc_to_guest(item));
            return;
        }
    }
    call_host(c, p, target, start, sel, args, hidden, stret, nil);
}

static void call_on_main(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                         uint32_t hidden, int stret)
{
    int waits = p->ret_kind != R_VOID || (p->ui & UI_STAYS), going = is_going(target);
    for (int i = 0; i < p->nargs; ++i) {
        waits |= p->args[i].kind == K_BLOCK || p->args[i].kind == K_POINTER_CONVERT || p->args[i].kind == K_POINTER;
        going |= is_going(object_argument(p, i, args));
    }
    if (waits || going) {
        NSMutableArray *answers = [[[NSMutableArray alloc] init] autorelease];
        void *it = target;
        void (^call)(void) = ^{ call_there(c, p, it, start, sel, args, hidden, stret, answers); };
        if ((p->ui & UI_ONLY_THERE) && !going) s32_main_now(call);
        else if (!asks_main(call)) call_without_main(c, p, target, start, sel, args, hidden, stret);
        return;
    }
    if (!left_to_main && is_set_already(p, target, sel, args)) return;
    uint32_t before = args - c->sp, used = before + p->guest_bytes, frame = gmalloc(used);
    memcpy(g2h(frame), g2h(c->sp), used);
    NSMutableData *state = [[NSMutableData alloc] initWithBytes:c length:sizeof(*c)];
    ((struct gcall *)[state mutableBytes])->sp = frame;
    NSMutableArray *held = [NSMutableArray array];
    for (int i = 0; i < p->nargs; ++i) {
        id value = object_argument(p, i, args);
        if (value) [held addObject:value];
    }
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    int busy = left_to_main++;
    s32_main_later_done(^{
        call_in_mode([state mutableBytes], p, target, start, sel, frame + before, hidden, stret);
        [held self];
        gfree(frame);
        --left_to_main;
    }, done);
    uint64_t limit = (uint64_t)(busy ? 1 : patience) * NSEC_PER_MSEC, most = may_wait();
    int did = s32_main_did(done, limit < most ? limit : most);
    has_waited();
    if (!did) {
        left_here = 1;
        if (!busy && patience > 1) patience /= 2;
    } else {
        const struct gcall *after = [state bytes];
        if (after->ret != c->ret) {
            uint32_t sp = c->sp;
            *c = *after;
            c->sp = sp;
            gw32(sp, c->ret);
        }
    }
    dispatch_release(done);
    [state release];
}

/* The main thread could draw between beginEditing and endEditing, so for a text in use both are left out and each change stands
   alone. A text that this thread began with before stays with it until the end, as it holds the text's lock. */
static __thread struct {
    id storage;
    int depth, left_out;
} edited[8];

static int edited_at(id storage)
{
    int k = 0;
    while (k < 8 && edited[k].storage != storage) ++k;
    return k;
}

static int leaves_editing_out(const struct plan *p, id storage)
{
    int k = edited_at(storage);
    if (k == 8) {
        if (p->special_arg < 0 || (k = edited_at(nil)) == 8) return 0;
        edited[k].left_out = s32_ui_in_use(p->ui, storage);
        edited[k].storage = storage;
    }
    if (!(edited[k].depth += p->special_arg)) edited[k].storage = nil;
    return edited[k].left_out;
}

static int is_edited_here(id target)
{
    id storage = [target isKindOfClass:[NSTextView class]] ? [target textStorage] : target;
    int k = [storage isKindOfClass:[NSTextStorage class]] ? edited_at(storage) : 8;
    return k < 8 && !edited[k].left_out;
}

static int loads_window(struct gcall *c, id target)
{
    id raised = nil;
    @try {
        s32_ui_load_window(target);
    } @catch (id exception) {
        raised = [[exception retain] autorelease];
    }
    if (raised) objc_throw_to_guest(c, raised);
    return !raised;
}

/* Whether the main thread has made the call. One that only asks waits for the changes that this thread left there. */
static int called_on_main(struct gcall *c, const struct plan *p, id target, Class start, SEL sel, uint32_t args,
                          uint32_t hidden, int stret)
{
    if (!p->ui || pthread_main_np()) return 0;
    if (!left_to_main) left_here = 0;
    if (p->ui & UI_CHANGES) {
        if ((p->ui & UI_LOADS) && !loads_window(c, target)) return 1;
        if ((!left_here && !s32_ui_in_use(p->ui, target)) || is_edited_here(target)) return 0;
        call_on_main(c, p, target, start, sel, args, hidden, stret);
        return 1;
    }
    if (left_here) asks_main(^{});
    return 0;
}

static void surface_redraw(id target, const NSRect *rect)
{
    if ([target isKindOfClass:[NSView class]] && s32_window_has_surface([target window])) {
        uint32_t unused = 0;
        SEL draw = @selector(drawRect:);
        struct gmethod *m = guest_method_for(target, draw, &unused);
        if (m && m->replaces) m = objc_host_method(object_getClass(target), m->sel);
        if (!m && objc_native_imp(target, draw) != [NSView instanceMethodForSelector:draw]) {
            s32_window_surface_uncover(target, rect);
            return;
        }
    }
    s32_window_surface_redraw(target, rect);
}

static int guest_waits; /* the main thread is in a nextEventMatchingMask: of the program */
static int posts_end_waits; /* another thread has posted an event while the main thread waited for one */
int s32_guest_waits(void) { return __atomic_load_n(&guest_waits, __ATOMIC_RELAXED); }

/* Where the main thread looks for events, outermost first. A program that throws out of a look never returns to it: look_left ends it. */
static struct { int depth, waits_before; } looks[64];
static int look_count;

static int look_begin(int waits)
{
    struct gthread *t = gthread_current();
    if (look_count == sizeof(looks) / sizeof(looks[0])) return look_count;
    looks[look_count].depth = t ? t->depth : 0;
    looks[look_count].waits_before = guest_waits;
    __atomic_store_n(&guest_waits, guest_waits + waits, __ATOMIC_RELAXED);
    return look_count++;
}

static void look_end(int look)
{
    if (look >= look_count) return;
    __atomic_store_n(&guest_waits, looks[look].waits_before, __ATOMIC_RELAXED);
    look_count = look;
}

static void look_left(int depth)
{
    int look = 0;
    while (look < look_count && looks[look].depth < depth) ++look;
    look_end(look);
}

@interface S32PostedEvents : NSObject
@end

/* Looking for an event runs the run loop, which comes here again for each event that waits: those are left to the first. */
@implementation S32PostedEvents
+ (void)deliver
{
    static int due;
    ++due;
    if (look_count) return;
    while (due > 0) {
        --due;
        NSEvent *event;
        int look = look_begin(0);
        @try {
            event = [NSApp nextEventMatchingMask:NSEventMaskApplicationDefined untilDate:[NSDate distantPast]
                                          inMode:[[NSRunLoop currentRunLoop] currentMode] dequeue:YES];
        } @finally {
            look_end(look);
        }
        if (!event) due = 0;
        else [NSApp sendEvent:event];
    }
}
@end

/* A wait for events inside -[NSApplication run] ends once per display refresh on macOS 27. Threads that end the wait of the
 * main one and need its answer would lose a refresh each time, so the wait begins in the run loop. */
static NSEvent *event_at_once(NSEventMask kinds, NSDate *until, NSString *mode, BOOL dequeue)
{
    if (![until isKindOfClass:[NSDate class]] || !mode) return nil;
    NSEvent *event = [NSApp nextEventMatchingMask:kinds untilDate:[NSDate distantPast] inMode:mode dequeue:dequeue];
    if (event || !s32_event_wait(mode, MIN(0.05, [until timeIntervalSinceNow]))) return event;
    return [NSApp nextEventMatchingMask:kinds untilDate:[NSDate distantPast] inMode:mode dequeue:dequeue];
}

static void unrecognized(struct gcall *c, id target, SEL sel)
{
    @try {
        [target doesNotRecognizeSelector:sel];
    } @catch (id exception) {
        objc_throw_to_guest(c, exception);
    }
}

/* 1 if the program's class has no such method: the message went to forwardInvocation: or was refused */
static int send_past_outlet_setter(struct gcall *c, id target, Class cls, SEL sel, uint32_t args)
{
    if (!s32_outlet_setter(target, cls, sel)) return 0;
    uint32_t gself = 0;
    id exception = nil;
    if (!guest_method_for(target, @selector(methodSignatureForSelector:), &gself) &&
        !guest_method_for(target, @selector(forwardingTargetForSelector:), &gself)) {
        unrecognized(c, target, sel);
        return 1;
    }
    @try {
        ((void (*)(id, SEL, id))_objc_msgForward)(target, sel, objc_from_guest(gr32(args)));
    } @catch (id e) {
        exception = e;
    }
    if (exception) objc_throw_to_guest(c, exception);
    return 1;
}

/* the result is what the called method declares: a method without one leaves anything in the register */
static int perform_by_host(struct gcall *c, const struct plan *p, const struct plan *other, id target, Class start, SEL sel, uint32_t args)
{
    if (!other || *otype_skip_qualifiers(other->ret.htype) == '@') return 0;
    struct plan like = *p;
    like.ret = other->ret;
    like.ret_kind = other->ret_kind == R_INT ? R_INT : R_VOID;
    like.ret_hleaf = other->ret_hleaf;
    like.ret_gleaf = other->ret_gleaf;
    like.ret_alignment = other->ret_alignment;
    like.ret_shared = other->ret_shared;
    like.ret_cf = other->ret_cf;
    like.simple = p->simple && (like.ret_kind == R_VOID || other->simple);
    like.fresh = NULL;
    like.adopt = NULL;
    c->eax = 0;
    call_host(c, &like, target, start, sel, args, 0, 0, nil);
    return 1;
}

/* A replacement reaches the system's method by a message to self. If the program's method for that message called super, or
   the system's code after an exchange, it must not get the message again. */
struct answer {
    id target;
    SEL sel;
    IMP imp;
    int depth;
};
static __thread struct answer answering;

static IMP native_imp_from(Class cls, SEL sel);

static int guest_depth(void)
{
    struct gthread *t = gthread_current();
    return t ? t->depth : 0;
}

/* What the system's method then sends to self does go to the program's method, as on a Mac. */
static IMP answer_begins(id self, SEL sel, struct answer *outer)
{
    if (answering.target != self || answering.sel != sel || answering.depth != guest_depth()) return NULL;
    *outer = answering;
    answering = (struct answer){0};
    return outer->imp;
}

static void answer_ends(const struct answer *outer) { answering = *outer; }

/* AppKit up to 10.7 took any number for the place and size of a view or window. Today it stops the program at one that is not
   finite, and for windows at one beyond an int; those get the limits that NSWindow's documentation names. */
enum { FARTHEST = 16000, LARGEST = 10000, BEYOND = 1000000000 };

/* Mac OS X 10.7 keeps the bottom left corner in setContentSize:, today's AppKit the top left one */
static int resize_from_bottom(NSWindow *window, uint32_t args)
{
    if ([window isSheet] || ([window styleMask] & NSWindowStyleMaskFullScreen)) return 0;
    float size[2];
    memcpy(size, g2h(args), sizeof(size));
    NSRect frame = [window frame];
    NSSize now = [window contentRectForFrameRect:frame].size;
    frame.size.width += size[0] - now.width;
    frame.size.height += size[1] - now.height;
    if ([window isVisible] && NSMaxY(frame) > NSMaxY([[window screen] visibleFrame])) frame = [window constrainFrameRect:frame toScreen:[window screen]];
    [window setFrame:frame display:YES];
    return 1;
}

static void finite_geometry(id target, uint32_t args, int count, int sizes)
{
    float values[4];
    memcpy(values, g2h(args), (size_t)count * 4);
    for (int k = 0; k < count; ++k) {
        int bad = !isfinite(values[k]), far = fabsf(values[k]) >= BEYOND;
        if (!bad && !far) continue;
        float value = 0;
        if ([target isKindOfClass:[NSWindow class]]) {
            if (!bad) value = copysignf(k >= sizes ? LARGEST : FARTHEST, values[k]);
        } else if (!bad || ![target isKindOfClass:[NSView class]]) {
            continue;
        }
        memcpy(g2h(args + 4 * (uint32_t)k), &value, 4);
    }
}

struct wanted_lock {
    id lock;
    SEL try;
    NSInteger condition;
};

static int lock_taken(void *context)
{
    const struct wanted_lock *w = context;
    return ((BOOL (*)(id, SEL, NSInteger))objc_msgSend)(w->lock, w->try, w->condition);
}

static void lock_condition(void *condition) { [(NSCondition *)condition lock]; }
static void unlock_condition(void *condition) { [(NSCondition *)condition unlock]; }
static int wait_for_condition(void *condition, uint64_t limit)
{
    @autoreleasepool {
        return [(NSCondition *)condition waitUntilDate:[NSDate dateWithTimeIntervalSinceNow:(double)limit / NSEC_PER_SEC]];
    }
}

static int is_plain_lock(id target)
{
    return [target isKindOfClass:[NSLock class]] || [target isKindOfClass:[NSRecursiveLock class]] ||
           [target isKindOfClass:[NSConditionLock class]];
}

static int handle_special(struct gcall *c, struct plan *p, id target, Class start, SEL sel, uint32_t self,
                          uint32_t args, uint32_t hidden, int stret)
{
    switch (p->special) {
    case SP_PIXEL: {
        if (![target isKindOfClass:[NSBitmapImageRep class]]) return 0;
        uint32_t pixel = gr32(args);
        NSInteger x = (int32_t)gr32(args + 4), y = (int32_t)gr32(args + 8);
        NSInteger count = [(NSBitmapImageRep *)target samplesPerPixel];
        if (count < 1) count = 1;
        if (count > 16) count = 16;
        NSUInteger host[16] = {0};
        int setting = sel == @selector(setPixel:atX:y:);
        for (NSInteger k = 0; setting && pixel && k < count; ++k) host[k] = gr32(pixel + 4 * (uint32_t)k);
        id exception = nil;
        @try {
            if (setting) [(NSBitmapImageRep *)target setPixel:host atX:x y:y];
            else [(NSBitmapImageRep *)target getPixel:host atX:x y:y];
        } @catch (id e) {
            exception = [[e retain] autorelease];
        }
        for (NSInteger k = 0; !setting && pixel && k < count; ++k) gw32(pixel + 4 * (uint32_t)k, (uint32_t)host[k]);
        if (exception) objc_throw_to_guest(c, exception);
        else R32(c, 0);
        return 1;
    }
    case SP_SORT_FUNCTION: {
        struct guest_sort sort = {gr32(args), gr32(args + 4)};
        if (!sort.function) return 0;
        id result = nil, exception = nil;
        int subviews = sel == @selector(sortSubviewsUsingFunction:context:);
        int in_place = subviews || sel == @selector(sortUsingFunction:context:);
        @try {
            if (subviews) [(NSView *)target sortSubviewsUsingFunction:guest_compare context:&sort];
            else if (in_place) [(NSMutableArray *)target sortUsingFunction:guest_compare context:&sort];
            else result = [(NSArray *)target sortedArrayUsingFunction:guest_compare context:&sort];
        } @catch (id e) {
            exception = [[e retain] autorelease];
        }
        if (exception) objc_throw_to_guest(c, exception);
        else R32(c, in_place ? 0 : objc_to_guest(result));
        return 1;
    }
    case SP_FORMAT: {
        uint32_t format = gr32(args + p->args[p->special_arg].goff);
        NSString *text = escaped(format_guest(format, args + p->guest_bytes, format_locale(p, sel, args)));
        call_host(c, p, target, start, sel, args, hidden, stret, text);
        return 1;
    }
    case SP_VALIST: {
        uint32_t format = gr32(args + p->args[p->special_arg].goff);
        uint32_t va = gr32(args + p->args[p->special_arg2].goff);
        NSString *text = escaped(format_guest(format, va, format_locale(p, sel, args)));
        struct plan *other = plan_for(start ? start : object_getClass(target), p->replacement, target);
        if (!other) return 0;
        call_host(c, other, target, start, p->replacement, args, hidden, stret, text);
        return 1;
    }
    case SP_LIST:
    case SP_PAIRS: {
        uint32_t first = args;
        uint32_t n = 0;
        while (gr32(first + 4 * n)) ++n;
        uint32_t items = p->special == SP_PAIRS ? n / 2 : n;
        id *objects = calloc(items ? items : 1, sizeof(id));
        id *keys = calloc(items ? items : 1, sizeof(id));
        for (uint32_t k = 0; k < items; ++k) {
            if (p->special == SP_PAIRS) {
                objects[k] = objc_from_guest(gr32(first + 8 * k));
                keys[k] = objc_from_guest(gr32(first + 8 * k + 4));
            } else {
                objects[k] = objc_from_guest(gr32(first + 4 * k));
            }
        }
        if (objc_trace > 1) {
            for (uint32_t k = 0; k < items; ++k) {
                fprintf(stderr, "32silicon: objc:   item %u %s (0x%08x)%s%s\n", k, objects[k] ? object_getClassName(objects[k]) : "nil",
                        gr32(first + (p->special == SP_PAIRS ? 8 : 4) * k), p->special == SP_PAIRS ? " for key " : "",
                        p->special == SP_PAIRS && keys[k] ? [[keys[k] description] UTF8String] : "");
            }
        }
        id result = nil, exception = nil;
        @try {
            if (p->special == SP_PAIRS) {
                result = ((id(*)(id, SEL, id *, id *, NSUInteger))objc_msgSend)(target, p->replacement, objects, keys, items);
            } else {
                result = ((id(*)(id, SEL, id *, NSUInteger))objc_msgSend)(target, p->replacement, objects, items);
            }
        } @catch (id e) {
            exception = [[e retain] autorelease];
        }
        free(objects);
        free(keys);
        if (exception) objc_throw_to_guest(c, exception);
        else R32(c, objc_to_guest(result));
        return 1;
    }
    case SP_PREDICATE:
    case SP_KEYED: {
        id first = objc_from_guest(gr32(args)), second = nil, result = nil, exception = nil;
        @try {
            if (p->special == SP_PREDICATE) {
                NSMutableArray *values = [NSMutableArray array];
                first = predicate_format(first, p->special_arg2 < 0 ? args + p->guest_bytes : gr32(args + p->args[p->special_arg2].goff), values);
                second = values;
            } else {
                second = [NSMutableDictionary dictionary];
                for (uint32_t a = args + 4; gr32(a); a += 8) [second setValue:objc_from_guest(gr32(a + 4)) forKey:objc_from_guest(gr32(a))];
            }
            result = ((id(*)(id, SEL, id, id))objc_msgSend)(target, p->replacement, first, second);
        } @catch (id e) {
            exception = [[e retain] autorelease];
        }
        if (exception) objc_throw_to_guest(c, exception);
        else R32(c, objc_to_guest(result));
        return 1;
    }
    case SP_TEXT_EDITING:
        if (![target isKindOfClass:[NSTextStorage class]]) return 0;
        if (!pthread_main_np() && leaves_editing_out(p, target)) return 1;
        note_text_editing(target, p->special_arg);
        return 0;
    case SP_WEB_ADDRESS:
        if (p->special_arg < p->nargs && *otype_skip_qualifiers(p->args[p->special_arg].htype) == '@')
            objc_note_web_address(objc_from_guest(gr32(args + p->args[p->special_arg].goff)));
        return 0;
    case SP_STRING_VALUE: {
        if (!__atomic_load_n(&text_editing_count, __ATOMIC_ACQUIRE) || start) return 0;
        if (![target isKindOfClass:[NSControl class]]) return 0;
        NSText *editor = [(NSControl *)target currentEditor];
        if (![editor isKindOfClass:[NSTextView class]] || !text_editing([(NSTextView *)editor textStorage])) return 0;
        R32(c, objc_to_guest([[[editor string] copy] autorelease]));
        return 1;
    }
    case SP_GRADIENT: {
        if (![target isKindOfClass:[NSGradient class]]) return 0;
        NSMutableArray *colors = [NSMutableArray array];
        CGFloat locations[256];
        for (uint32_t a = args; colors.count < 256 && gr32(a); a += 12) {
            id color = objc_from_guest(gr32(a));
            if (!color) break;
            double location;
            memcpy(&location, g2h(a + 4), sizeof(location));
            locations[colors.count] = location;
            [colors addObject:color];
        }
        id result = nil, exception = nil;
        @try {
            result = [(NSGradient *)target initWithColors:colors atLocations:locations
                                               colorSpace:[NSColorSpace genericRGBColorSpace]];
        } @catch (id e) {
            exception = [[e retain] autorelease];
        }
        if (exception) objc_throw_to_guest(c, exception);
        else R32(c, objc_to_guest(result));
        return 1;
    }
    case SP_FASTENUM:
        if (p->nargs != 3) return 0;
        fast_enumeration(c, target, args);
        return 1;
    case SP_METHOD_FOR:
        R32(c, objc_lookup_imp(self, gr32(args), 0));
        return 1;
    case SP_INSTANCE_METHOD_FOR: {
        uint32_t gsel = sel_canonical(gr32(args));
        struct gclass *g = gclass_at(self);
        struct gmethod *m = g && !g->meta ? gclass_find(g, gsel) : NULL;
        if (!m && object_isClass(target)) {
            m = objc_host_method((Class)target, gsel);
        }
        if (m) R32(c, m->imp);
        else R32(c, object_isClass(target) ? class_forwarder((Class)target, sel_host(gsel)) : forwarders[0]);
        return 1;
    }
    case SP_BYTES:
    case SP_MUTABLE_BYTES:
    case SP_BITMAP:
        if (p->nargs != 0) return 0;
        return pointer_return(c, p, target, start, sel, args, hidden, stret);
    case SP_NEXT_EVENT: {
        if (stret || p->nargs != 4 || target != NSApp) return 0;
        s32_cocoa_loop = 1;
        static id distant_past;
        if (!distant_past) distant_past = [[NSDate distantPast] retain];
        id until = objc_from_guest(gr32(args + p->args[p->special_arg].goff));
        if (!pthread_main_np()) {
            /* macOS now raises here; it used to look in a queue of the thread's own, where no event arrives */
            if ([until isKindOfClass:[NSDate class]] && [until timeIntervalSinceNow] > 0) [NSThread sleepUntilDate:until];
            R32(c, 0);
            return 1;
        }
        uint32_t kinds = gr32(args + p->args[0].goff);
        int waits = until && until != distant_past && !([until isKindOfClass:[NSDate class]] && [until timeIntervalSinceNow] <= 0), none = 0;
        id mode = objc_from_guest(gr32(args + p->args[2].goff)), raised = nil;
        if (![mode isKindOfClass:[NSString class]]) mode = nil;
        if (waits) s32_hid_events_taken();
        NSEvent *event = nil;
        int look = look_begin(1);
        @try {
            if (!waits) none = s32_event_poll_skip(kinds, mode) || s32_event_poll_empty(mode);
            if (!none) s32_event_poll_reset();
            if (waits && __atomic_load_n(&posts_end_waits, __ATOMIC_RELAXED) && [NSApp isRunning]) {
                event = event_at_once(kinds, until, mode, (gr32(args + p->args[3].goff) & 0xff) != 0);
            }
            if (!none && !event) call_host(c, p, target, start, sel, args, hidden, stret, nil);
        } @catch (id e) {
            raised = [[e retain] autorelease];
        } @finally {
            look_end(look);
        }
        if (raised) {
            objc_throw_to_guest(c, raised);
            return 1;
        }
        if (none) {
            R32(c, 0);
            return 1;
        }
        if (event) R32(c, objc_to_guest(event));
        if (c->eax) s32_event_peek_found(objc_from_guest(c->eax));
        s32_event_poll_done(c->eax != 0, kinds);
        return 1;
    }
    case SP_POST_EVENT: {
        s32_event_poll_reset();
        /* On macOS 27, -[NSApplication run] hands over posted events once per display refresh, whereas a
         * nextEventMatchingMask: call gets them at once. Programs that give the main thread work this way
         * and wait for it would lose a refresh each time. */
        if (!stret && p->nargs == 2 && target == NSApp && !pthread_main_np() && [NSApp isRunning]) {
            id event = objc_from_guest(gr32(args + p->args[0].goff));
            BOOL at_start = (gr32(args + p->args[1].goff) & 0xff) != 0;
            if ([event isKindOfClass:[NSEvent class]] && [(NSEvent *)event type] == NSEventTypeApplicationDefined) {
                static NSArray *modes;
                static dispatch_once_t once;
                dispatch_once(&once, ^{
                    modes = [@[NSDefaultRunLoopMode, NSModalPanelRunLoopMode] retain];
                });
                if (s32_guest_waits()) __atomic_store_n(&posts_end_waits, 1, __ATOMIC_RELAXED);
                [NSApp postEvent:event atStart:at_start];
                [S32PostedEvents performSelectorOnMainThread:@selector(deliver) withObject:nil waitUntilDone:NO modes:modes];
                return 1;
            }
        }
        return 0;
    }
    case SP_CONTENT_VIEW: {
        if (stret || p->nargs) return 0;
        id view = objc_full_screen_content_view(target);
        if (!view) view = objc_lost_content_view(target);
        if (!view) return 0;
        R32(c, objc_to_guest(view));
        return 1;
    }
    case SP_IN_FULL_SCREEN: {
        if (stret || p->nargs) return 0;
        int state = objc_full_screen_state(target);
        if (state < 0) return 0;
        R32(c, (uint32_t)state);
        return 1;
    }
    case SP_FILE:
    case SP_PATH:
    case SP_WRITES: {
        const int slots[2] = {p->special_arg, p->special_arg2};
        const path_map maps[2] = {p->special == SP_FILE ? s32_read_file : p->special == SP_PATH ? s32_system_file : s32_new_file,
                                  s32_new_file};
        id asked[2] = {nil, nil}, files[2] = {nil, nil};
        for (int k = 0; k < 2 && slots[k] >= 0; ++k) {
            if (slots[k] >= p->nargs || *otype_skip_qualifiers(p->args[slots[k]].htype) != '@') return 0;
            asked[k] = objc_from_guest(gr32(args + p->args[slots[k]].goff));
            @try {
                files[k] = asked[k] ? system_file_argument(asked[k], maps[k]) : nil;
            } @catch (id e) {
                files[k] = nil;
            }
        }
        /* no file to copy, move or link: an exception since the 10.6 SDK */
        if (slots[1] >= 0 && !asked[0] && asked[1] && s32_sdk_release() < 6) {
            R32(c, 0);
            return 1;
        }
        int moves = sel == @selector(changeCurrentDirectoryPath:);
        if (!files[0] && !files[1] && !moves && p->special != SP_WRITES) return 0;
        if (files[0] || files[1]) call_host_general(c, p, target, start, sel, args, hidden, stret, files[0], files[1]);
        else call_host(c, p, target, start, sel, args, hidden, stret, nil);
        if (moves) s32_chdir(0);
        int object = *otype_skip_qualifiers(p->ret.htype) == '@';
        if (p->special != SP_WRITES || p->ret_kind == R_VOID || (object ? c->eax : c->eax & 0xff)) return 1;
        id file = files[0] ?: asked[0], path = [file isKindOfClass:[NSURL class]] ? [(NSURL *)file path] : file;
        if (![path isKindOfClass:[NSString class]] || ![path length]) return 1;
        if (sel == @selector(isWritableFileAtPath:) && s32_access([path fileSystemRepresentation], W_OK) == 0) R32(c, 1);
        else s32_note_unwritable([path fileSystemRepresentation]);
        return 1;
    }
    case SP_RESPONDS: {
        SEL asked = sel_host(gr32(args));
        if (!asked || !s32_outlet_setter(target, sel == @selector(respondsToSelector:) ? object_getClass(target) : (Class)target, asked)) return 0;
        c->eax = 0;
        return 1;
    }
    case SP_OUTLET:
        return send_past_outlet_setter(c, target, start ? start : object_getClass(target), sel, args);
    case SP_PERFORM: {
        if (stret || p->nargs != p->special_arg + 1) return 0;
        SEL inner = sel_host(gr32(args));
        if (inner && send_past_outlet_setter(c, target, object_getClass(target), inner, args + 4)) return 1;
        struct plan *other = inner ? plan_for(object_getClass(target), inner, target) : NULL;
        int places = other && (other->special == SP_PLACE || other->special == SP_PLACE_ORDER);
        if (!other || (other->special && !places) || other->nargs != p->special_arg)
            return perform_by_host(c, p, other, target, start, sel, args);
        for (int i = 0; i < other->nargs; ++i)
            if (other->args[i].gsize != 4) return perform_by_host(c, p, other, target, start, sel, args);
        uint32_t unused = 0; /* the program's method runs on the thread that asks for it, as with a plain message */
        if (guest_method_for(target, inner, &unused) || !called_on_main(c, other, target, Nil, inner, args + 4, hidden, 0))
            call_in_mode(c, other, target, Nil, inner, args + 4, hidden, 0);
        return 1;
    }
    case SP_CODE_VALUES: {
        id exception = nil;
        @try {
            objc_code_values(target, args, p->special_arg);
        } @catch (id e) {
            exception = [[e retain] autorelease];
        }
        if (exception) objc_throw_to_guest(c, exception);
        return 1;
    }
    case SP_REDRAW:
        if (sel == @selector(setNeedsDisplayInRect:) || sel == @selector(displayRect:)) {
            float r[4];
            memcpy(r, g2h(args), sizeof(r));
            NSRect rect = NSMakeRect(r[0], r[1], r[2], r[3]);
            surface_redraw(target, &rect);
            if (sel == @selector(setNeedsDisplayInRect:) && s32_redraw_later(target, &rect)) return 1;
        } else if (sel != @selector(setNeedsDisplay:) || (uint8_t)gr32(args)) {
            surface_redraw(target, NULL);
            if (sel == @selector(setNeedsDisplay:) && s32_redraw_later(target, NULL)) return 1;
        }
        if (sel == @selector(setNeedsDisplayInRect:) || sel == @selector(setNeedsDisplay:)) return 0;
        /* fall through */
    case SP_DISPLAY:
        if (p->ui && !pthread_main_np() && (left_here || s32_ui_in_use(p->ui, target))) return 0;
        s32_redraw_wanted(target);
        if (!pthread_main_np()) return 0;
        {
            const char *name = sel_getName(sel);
            NSRect area = NSZeroRect;
            int part = strstr(name, "Rect") != NULL;
            if (part) {
                float r[4];
                memcpy(r, g2h(args), sizeof(r));
                area = NSMakeRect(r[0], r[1], r[2], r[3]);
            }
            s32_nsopengl_display(target, part ? &area : NULL, strstr(name, "IfNeeded") != NULL,
                                 ^{ call_host(c, p, target, start, sel, args, hidden, stret, nil); });
        }
        return 1;
    case SP_GEOMETRY:
        finite_geometry(target, args, sel == @selector(setFrameSize:) || sel == @selector(setBoundsSize:) || sel == @selector(setBoundsOrigin:) ? 2 : 4, 2);
        if (s32_display_lift() && is_window(target)) s32_mode_to_desktop(target, sel, g2h(args));
        return s32_mode_placed && (sel == @selector(setFrame:) || sel == @selector(setFrameSize:)) && [target isKindOfClass:[NSView class]] &&
               s32_mode_content_moves(target, sel, g2h(args), ^{ call_host(c, p, target, start, sel, args, hidden, stret, nil); });
    case SP_PLACE:
    case SP_PLACE_ORDER:
        if (sel == @selector(setFrameOrigin:) || sel == @selector(setFrameTopLeftPoint:)) finite_geometry(target, args, 2, 2);
        else if (sel == @selector(setContentSize:)) finite_geometry(target, args, 2, 0);
        else if (sel == @selector(setFrame:display:) || sel == @selector(setFrame:display:animate:)) finite_geometry(target, args, 4, 2);
        if (sel == @selector(setFrameOrigin:) && s32_mode_placed && [target isKindOfClass:[NSView class]] &&
            s32_mode_content_moves(target, sel, g2h(args), ^{ call_host(c, p, target, start, sel, args, hidden, stret, nil); })) return 1;
        if (!pthread_main_np() || !is_window(target)) return 0;
        if (s32_display_lift() || (p->special == SP_PLACE_ORDER ? s32_display_mapped() : s32_display_mode_switched())) {
            call_in_mode(c, p, target, start, sel, args, hidden, stret);
            return 1;
        }
        return sel == @selector(setContentSize:) && !start && resize_from_bottom(target, args);
    case SP_UNCOVER:
        if (sel == @selector(setContentView:) && s32_display_mode_switched() && pthread_main_np() && is_window(target)) {
            call_in_mode(c, p, target, start, sel, args, hidden, stret);
            return 1;
        }
        if ([target isKindOfClass:[NSWindow class]]) s32_window_surface_uncover([target contentView], NULL);
        else if ([target isKindOfClass:[NSView class]] && (sel != @selector(setHidden:) || (uint8_t)gr32(args)))
            s32_window_surface_uncover(target, NULL);
        return 0;
    case SP_LOCK: {
        if (start || stret || !pthread_main_np() || !(sel == @selector(lock) ? is_plain_lock(target) : [target isKindOfClass:[NSConditionLock class]]))
            return 0;
        struct wanted_lock wanted = {target, p->replacement, p->nargs ? (NSInteger)(int32_t)gr32(args) : 0};
        if (lock_taken(&wanted)) return 1;
        if (s32_main_locks_plainly()) return 0;
        s32_main_until(target, 1, lock_taken, &wanted);
        return 1;
    }
    case SP_UNLOCK:
        call_host(c, p, target, start, sel, args, hidden, stret, nil);
        if (__atomic_load_n(&s32_main_wants, __ATOMIC_SEQ_CST) == target) s32_main_unlocked();
        return 1;
    case SP_SLEEP:
        if (target == (id)[NSThread class]) s32_main_works();
        return 0;
    case SP_CONDITION: {
        if (start || stret || !pthread_main_np() || ![target isKindOfClass:[NSCondition class]]) return 0;
        uint64_t limit = UINT64_MAX;
        if (p->nargs) {
            double left = [(NSDate *)object_argument(p, 0, args) timeIntervalSinceNow];
            limit = left <= 0 ? 0 : left < 1e9 ? (uint64_t)(left * NSEC_PER_SEC) : UINT64_MAX;
        }
        const struct s32_condition condition = {target, lock_condition, unlock_condition, wait_for_condition};
        R32(c, (uint32_t)s32_main_condition(&condition, limit));
        return 1;
    }
    case SP_SIGNAL:
        if ([target isKindOfClass:[NSCondition class]]) s32_main_cond_signal(target);
        return 0;
    case SP_OPERATIONS: {
        if (start || !pthread_main_np()) return 0;
        const int all = [target isKindOfClass:[NSOperationQueue class]];
        if (all ? ![(NSOperationQueue *)target operationCount] : ![target isKindOfClass:[NSOperation class]] || [(NSOperation *)target isFinished]) return 0;
        if (s32_main_locks_plainly()) return 0;
        s32_main_while(^{
            if (all) [(NSOperationQueue *)target waitUntilAllOperationsAreFinished];
            else [(NSOperation *)target waitUntilFinished];
        });
        return 0;
    }
    case SP_FOCUS:
        if (s32_drawing_focus(target, sel)) {
            c->eax = 1;
            return 1;
        }
        /* fall through */
    case SP_KEPT:
        if (p->special == SP_KEPT) {
            if (!cf_is_immortal(target)) return 0;
            R32(c, self);
            return 1;
        }
        /* fall through */
    case SP_APPLICATION:
        if (p->special == SP_APPLICATION) {
            s32_before_app();
            return 0;
        }
        /* fall through */
    case SP_MODE:
        if (p->special == SP_MODE && !s32_mode_answers(target, sel)) return 0;
        /* fall through */
    case SP_REPLACE:
        if (!p->replacement || ![target respondsToSelector:p->replacement]) return 0;
        {
            struct plan *other = plan_for(start ? start : object_getClass(target), p->replacement, target);
            if (!other) return 0;
            const struct answer outer = answering;
            IMP imp = p->original ? p->original : start ? native_imp_from(start, sel) : NULL;
            if (imp) answering = (struct answer){target, sel, imp, guest_depth()};
            call_host(c, other, target, start, p->replacement, args, hidden, stret, nil);
            answering = outer;
        }
        return 1;
    default:
        return 0;
    }
}

static void report_unknown(uint32_t self, uint32_t gsel)
{
    static int reported;
    if (reported++ < 16) {
        const char *name = gsel && gmem_is_mapped(gsel, 1) ? (const char *)g2h(gsel) : "?";
        const char *cls = NULL, *missing = objc_missing_superclass(self, &cls);
        if (missing) s32_warn("objc: message %s sent to the class %s, whose superclass %s is missing", name, cls, missing);
        else s32_warn("objc: message %s sent to 0x%08x, which is not an object this runtime knows", name, self);
    }
}

IMP objc_native_imp(id self, SEL sel);

static int finish_explicit_dealloc(id target)
{
    if (target == releasing || object_isClass(target)) return 0;
    struct gclass *g = gclass_for_host_class(object_getClass(target));
    if (!g || g->meta) return 0;
    IMP release = objc_native_imp(target, @selector(release));
    if (!release) return 0;
    pthread_mutex_lock(&finished_lock);
    umap_put(&finished, (uintptr_t)target, 1);
    pthread_mutex_unlock(&finished_lock);
    s32_debug("objc: %s was sent dealloc directly; it is freed once the host lets go of it", object_getClassName(target));
    ((void (*)(id, SEL))release)(target, @selector(release));
    return 1;
}

static int take_finished(id object)
{
    pthread_mutex_lock(&finished_lock);
    int found = umap_get(&finished, (uintptr_t)object, NULL);
    if (found) umap_del(&finished, (uintptr_t)object);
    pthread_mutex_unlock(&finished_lock);
    return found;
}

static id alert_class;

__attribute__((constructor)) static void find_alert_class(void) { alert_class = (id)objc_getClass("NSAlert"); }

/* An object without the method may name another that has it: the program goes on in that object's method, with the
   same arguments, as if it had sent the message there. */
static int send_on(struct gcall *c, id target, SEL sel, uint32_t gsel, unsigned base)
{
    id other = nil;
    @try {
        other = class_respondsToSelector(object_getClass(target), @selector(forwardingTargetForSelector:)) ? [target forwardingTargetForSelector:sel] : nil;
    } @catch (id exception) {
        objc_throw_to_guest(c, exception);
        return 1;
    }
    if (!other || other == target) return 0;
    static uint32_t go_on;
    if (!go_on) go_on = loader_lookup_global("_s32_objc_go_on");
    if (!go_on) return 0;
    const uint32_t value = objc_to_guest(other);
    gw32(c->sp + 4 + 4 * base, value);
    c->eax = objc_lookup_imp(value, gsel, (int)base);
    c->edx = c->ret;
    c->pop = 0;
    c->ret = go_on;
    gw32(c->sp, go_on);
    return 1;
}

static void forward(struct gcall *c, int stret, int super)
{
    unsigned base = stret ? 1 : 0;
    uint32_t hidden = stret ? A(c, 0) : 0;
    uint32_t self = A(c, base);
    int stable;
    SEL sel;
    struct thread_cache *t = thread_cache(__atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE));
    uint32_t gsel = selector_pair_in(t, A(c, base + 1), &stable, &sel);
    Class start = Nil;
    if (super) {
        start = pending_super;
        pending_super = Nil;
    }
    if (stret) {
        c->eax = hidden;
        c->pop = 4;
    }
    id target = objc_from_guest(self);
    if (!target) {
        report_unknown(self, gsel);
        return;
    }
    if (target == alert_class && !pthread_main_np()) {
        Class other = s32_thread_alert_class(sel);
        if (other) target = (id)other;
    }
    Class cls = start ? start : object_getClass(target);
    if (objc_trace) {
        fprintf(stderr, "32silicon: objc: guest sends %c[%s %s]%s\n", object_isClass(target) ? '+' : '-',
                object_getClassName(target), sel_getName(sel), start ? " to super" : "");
    }
    struct leaving *goes = NULL;
    /* sent to an object that is still alive: the host may put it in an autorelease pool meanwhile and release it again */
    if (!start && sel == @selector(dealloc) && target != releasing && !object_isClass(target)) sel = @selector(release);
    if (start && sel == @selector(dealloc)) {
        if (finish_explicit_dealloc(target) || leave(target, class_getMethodImplementation(start, sel))) return;
        if (leaving && leaving->object == target) goes = leaving;
    }
    if (start && target == focus_bracket && (sel == @selector(lockFocus) || sel == @selector(unlockFocus))) return;
    struct plan *p = plan_for_in(t, cls, sel, target);
    if (!p && !start && send_on(c, target, sel, gsel, base)) return;
    if (!p) {
        unrecognized(c, target, sel);
        return;
    }
    uint32_t args = c->sp + 4 + 4 * (base + 2);
    if (p->special && handle_special(c, p, target, start, sel, self, args, hidden, stret)) return;
    if (called_on_main(c, p, target, start, sel, args, hidden, stret)) return;
    call_host(c, p, target, start, sel, args, hidden, stret, nil);
    if (goes) goes->gone = 1;
    else if (p->changes_object) twin_refresh(self);
}

BRIDGE(b_forward)
{
    forward(c, 0, 0);
}

BRIDGE(b_forward_stret)
{
    forward(c, 1, 0);
}

BRIDGE(b_forward_super)
{
    forward(c, 0, 1);
}

BRIDGE(b_forward_super_stret)
{
    forward(c, 1, 1);
}

static pthread_mutex_t class_forwarders_lock = PTHREAD_MUTEX_INITIALIZER;
static struct umap class_forwarders, class_of_forwarder;

static void forward_from_class(struct gcall *c, int stret)
{
    uint64_t v = 0;
    pthread_mutex_lock(&class_forwarders_lock);
    int found = umap_get(&class_of_forwarder, c->id, &v);
    pthread_mutex_unlock(&class_forwarders_lock);
    pending_super = found ? (Class)(uintptr_t)v : Nil;
    forward(c, stret, found);
}

BRIDGE(b_forward_class)
{
    forward_from_class(c, 0);
}

BRIDGE(b_forward_class_stret)
{
    forward_from_class(c, 1);
}

static uint32_t class_forwarder(Class cls, SEL sel)
{
    struct plan *p = sel && class_getInstanceMethod(cls, sel) ? plan_for(cls, sel, nil) : NULL;
    int stret = p && p->ret_kind == R_STRUCT_MEM;
    uint64_t key = (uint64_t)(uintptr_t)cls | (uint64_t)stret, v = 0;
    pthread_mutex_lock(&class_forwarders_lock);
    if (!umap_get(&class_forwarders, key, &v)) {
        v = bridge_callback(stret ? b_forward_class_stret : b_forward_class, "objc forward from class");
        umap_put(&class_forwarders, key, v);
        umap_put(&class_of_forwarder, ((uint32_t)v - STUB_BASE) / STUB_SIZE, (uintptr_t)cls);
    }
    pthread_mutex_unlock(&class_forwarders_lock);
    return (uint32_t)v;
}

struct original {
    Class cls;
    SEL sel;
    struct plan plan;
};
static struct umap original_of_stub;

static struct original *original_at(uint32_t stub)
{
    uint64_t v = 0;
    pthread_mutex_lock(&class_forwarders_lock);
    umap_get(&original_of_stub, stub, &v);
    pthread_mutex_unlock(&class_forwarders_lock);
    return (struct original *)(uintptr_t)v;
}

/* the system's code when a method has it again, or that of another method of the system */
static IMP original_code(uint32_t imp)
{
    struct original *o = imp >= STUB_BASE && imp < STUB_END ? original_at((imp - STUB_BASE) / STUB_SIZE) : NULL;
    return o ? o->plan.original : NULL;
}

static int variadic(const struct plan *p)
{
    int kind = p->special;
    return kind == SP_FORMAT || kind == SP_LIST || kind == SP_PAIRS || kind == SP_KEYED || kind == SP_GRADIENT || kind == SP_CODE_VALUES ||
           (kind == SP_PREDICATE && p->special_arg2 < 0);
}

static void call_original(struct gcall *c, int stret)
{
    struct original *o = original_at(c->id);
    uint32_t hidden = stret ? A(c, 0) : 0, self = A(c, stret ? 1 : 0), args = c->sp + 4 + 4 * (stret ? 3 : 2);
    id target = self ? objc_from_guest(self) : nil;
    if (!o || !target || !descends_from(object_getClass(target), o->cls)) {
        forward(c, stret, 0);
        return;
    }
    if (stret) {
        c->eax = hidden;
        c->pop = 4;
    }
    struct plan *p = &o->plan;
    int kind = p->special;
    if ((variadic(p) || kind == SP_BYTES || kind == SP_MUTABLE_BYTES || kind == SP_BITMAP || kind == SP_REPLACE) &&
        handle_special(c, p, target, Nil, o->sel, self, args, hidden, stret)) return;
    if (called_on_main(c, p, target, Nil, o->sel, args, hidden, stret)) return;
    call_host(c, p, target, Nil, o->sel, args, hidden, stret, nil);
}

BRIDGE(b_call_original)
{
    call_original(c, 0);
}

BRIDGE(b_call_original_stret)
{
    call_original(c, 1);
}

/* The code a method of the system has now. It stays reachable when the program gives the method other code. */
uint32_t objc_original_imp(Class cls, Method method)
{
    SEL sel = method_getName(method);
    struct plan *p = plan_for(cls, sel, nil);
    if (!p) return 0;
    struct original *o = calloc(1, sizeof(*o));
    o->cls = cls;
    o->sel = sel;
    o->plan = *p;
    o->plan.original = method_getImplementation(method);
    uint32_t stub = bridge_callback(p->ret_kind == R_STRUCT_MEM ? b_call_original_stret : b_call_original, "objc original method");
    pthread_mutex_lock(&class_forwarders_lock);
    umap_put(&original_of_stub, (stub - STUB_BASE) / STUB_SIZE, (uintptr_t)o);
    pthread_mutex_unlock(&class_forwarders_lock);
    return stub;
}

uint32_t objc_forwarder(int stret)
{
    return forwarders[stret ? 1 : 0];
}

int objc_is_forwarder(uint32_t imp) { return imp && (imp == forwarders[0] || imp == forwarders[1]); }

BRIDGE(b_block_autorelease)
{
    enum { NEEDS_FREE = 1 << 24 };
    if (gr32(A(c, 0) + 4) & NEEDS_FREE) {
        S32GuestBlock *holder = [[S32GuestBlock alloc] init];
        holder->block = A(c, 0);
        [holder autorelease];
    }
    R32(c, A(c, 0));
}

static uint32_t block_method(uint32_t gsel)
{
    static uint32_t later;
    const char *name = g2h(gsel);
    if (!strcmp(name, "copy") || !strcmp(name, "copyWithZone:")) return block_symbols[3];
    if (!strcmp(name, "release")) return block_symbols[4];
    if (!strcmp(name, "self")) return block_symbols[5];
    if (!strcmp(name, "retain")) return block_symbols[6];
    if (strcmp(name, "autorelease")) return 0;
    if (!later) later = bridge_callback(b_block_autorelease, "block autorelease");
    return later;
}

static unsigned kvo_observed;
static struct umap kvo_blocks;
static int kvo_is_observed(uint32_t block);
static int kvo_routes_to_host(uint32_t block, struct gclass *g, uint32_t gsel);
static IMP own_imp(Class cls, SEL sel);
static int our_imp(IMP imp);

/* A method the program added to a host class that one of its own classes descends from. Called through the host it would
   lose its variable arguments. */
static struct gmethod *inherited_category_method(struct gclass *g, uint32_t gsel)
{
    if (!objc_host_categories_exist()) return NULL;
    SEL sel = sel_host(gsel);
    for (Class k = g->native; k; k = class_getSuperclass(k)) {
        struct gclass *category = objc_host_category_record(k, 0);
        struct gmethod *m = category ? gclass_find_own(category, gsel) : NULL;
        if (m) return m;
        IMP imp = own_imp(k, sel);
        if (imp && !our_imp(imp)) return NULL;
    }
    return NULL;
}

/* The method of the program that a message to a class of the system reaches. One that stands in for the system's code is
   not reached past a class that has other code for the message. */
struct gmethod *objc_host_method(Class cls, uint32_t gsel)
{
    if (!objc_host_categories_exist()) return NULL;
    for (Class k = cls; k; k = class_getSuperclass(k)) {
        struct gclass *category = objc_host_category_record(k, 0);
        struct gmethod *m = category ? gclass_find_own(category, gsel) : NULL;
        if (!m) continue;
        for (Class below = cls; m->replaces && below != k; below = class_getSuperclass(below)) {
            IMP imp = own_imp(below, sel_host(gsel));
            if (imp && !our_imp(imp)) return NULL;
        }
        return m;
    }
    return NULL;
}

uint32_t objc_lookup_imp(uint32_t self, uint32_t gsel, int stret)
{
    uint32_t raw = gsel, isa = 0;
    uint32_t generation = __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE);
    struct thread_cache *t = thread_cache(generation);
    int handle = self >= HANDLE_BASE && handle_is(self);
    int cached = 0;
    int observed = !handle && __atomic_load_n(&kvo_observed, __ATOMIC_ACQUIRE) && kvo_is_observed(self);
    if (self && t && objc_trace <= 1 && !handle && !observed && gmem_is_mapped(self, 4)) {
        isa = gr32(self);
        struct send_entry *e = isa ? &t->send[send_slot(isa, raw, SEND_SLOTS)] : NULL;
        if (e && e->cls == isa && e->sel == raw) return e->method ? e->method->imp : forwarders[stret ? 1 : 0];
        cached = 1;
    }
    int stable;
    gsel = selector_pair_in(t, gsel, &stable, NULL);
    struct gclass *g = handle ? NULL : objc_receiver_class(self);
    if (!g && !handle && guest_block(self)) {
        uint32_t imp = block_method(gsel);
        if (imp) return imp;
    }
    if (g) {
        struct gclass *k = g->meta ? g->peer : g;
        if (__atomic_load_n(&k->init_state, __ATOMIC_ACQUIRE) != 2) gclass_ensure_initialized(k);
        if (observed && !g->meta && kvo_routes_to_host(self, g, gsel)) return forwarders[stret ? 1 : 0];
        struct gmethod *m = gclass_find(g, gsel);
        if (!m) m = inherited_category_method(g, gsel);
        if (objc_trace > 1 && m) {
            fprintf(stderr, "32silicon: objc: guest sends %c[%s %s] (guest)\n", g->meta ? '+' : '-', g->name,
                    gmem_is_mapped(gsel, 1) ? (const char *)g2h(gsel) : "?");
        }
        if (cached && stable && isa == g->addr && __atomic_load_n(&k->init_state, __ATOMIC_ACQUIRE) == 2 &&
            t->generation == generation && __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE) == generation) {
            struct send_entry *e = &t->send[send_slot(isa, raw, SEND_SLOTS)];
            e->cls = isa;
            e->sel = raw;
            e->method = m;
        }
        return m ? m->imp : forwarders[stret ? 1 : 0];
    }
    if (objc_host_categories_exist()) {
        id object = objc_from_guest(self);
        if (!object) return forwarders[stret ? 1 : 0];
        Class cls = object_getClass(object);
        struct host_entry *e = t && stable ? &t->hosts[send_slot((uint32_t)((uintptr_t)cls >> 3), raw, HOST_SLOTS)] : NULL;
        if (e && e->cls == cls && e->sel == raw) return e->method ? e->method->imp : forwarders[stret ? 1 : 0];
        struct gmethod *m = objc_host_method(cls, gsel);
        if (e && t->generation == generation && __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE) == generation) {
            e->cls = cls;
            e->sel = raw;
            e->method = m;
        }
        if (m) return m->imp;
    }
    else if (cached && stable && objc_class_host(isa) && t->generation == generation &&
             __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE) == generation)
        t->send[send_slot(isa, raw, SEND_SLOTS)] = (struct send_entry){isa, raw, NULL};
    return forwarders[stret ? 1 : 0];
}

static uint32_t lookup_super(uint32_t super_struct, uint32_t gsel, int stret)
{
    uint32_t start = gr32(super_struct + 4);
    uint32_t raw = gsel;
    uint32_t generation = __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE);
    struct thread_cache *t = start ? thread_cache(generation) : NULL;
    if (t) {
        struct send_entry *e = &t->super[send_slot(start, raw, SUPER_SLOTS)];
        if (e->cls == start && e->sel == raw && e->method) return e->method->imp;
    }
    int stable;
    gsel = sel_canonical_stable(gsel, &stable);
    struct gclass *g = gclass_at(start);
    Class host;
    if (g) {
        struct gmethod *m = gclass_find(g, gsel);
        if (!m) m = inherited_category_method(g, gsel);
        if (m && t && stable && t->generation == generation &&
            __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE) == generation) {
            struct send_entry *e = &t->super[send_slot(start, raw, SUPER_SLOTS)];
            e->cls = start;
            e->sel = raw;
            e->method = m;
        }
        if (m) return m->imp;
        host = g->native;
    } else {
        host = objc_class_host(start);
        struct gmethod *m = objc_host_method(host, gsel);
        if (m) return m->imp;
    }
    pending_super = host;
    return super_forwarders[stret ? 1 : 0];
}

BRIDGE(b_lookup)
{
    R32(c, objc_lookup_imp(A(c, 0), A(c, 1), 0));
}

/* what the caches know already, without leaving translated code */
static uint32_t l_lookup(const uint32_t *a)
{
    uint32_t self = a[0], raw = a[1], generation = __atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE);
    struct thread_cache *t = objc_trace <= 1 ? thread_cache(generation) : NULL;
    if (t && self >= HANDLE_BASE && handle_is(self)) {
        if (!objc_host_categories_exist()) return forwarders[0];
    } else if (t && !__atomic_load_n(&kvo_observed, __ATOMIC_ACQUIRE) && gmem_is_mapped(self, 4)) {
        uint32_t isa = gr32(self);
        struct send_entry *e = &t->send[send_slot(isa, raw, SEND_SLOTS)];
        if (isa && e->cls == isa && e->sel == raw) return e->method ? e->method->imp : forwarders[0];
    }
    static uint32_t slow;
    if (!slow) slow = loader_lookup_global("_s32_objc_send_slow");
    if (!slow) s32_fatal("libs32.dylib comes from another build of 32Silicon than the program: patch the game again");
    return slow;
}

const struct bridge_leaf bridge_objc_leaves[] = {{b_lookup, l_lookup}};
const unsigned bridge_objc_leaf_count = sizeof(bridge_objc_leaves) / sizeof(bridge_objc_leaves[0]);

BRIDGE(b_lookup_slow)
{
    R32(c, objc_lookup_imp(A(c, 0), A(c, 1), 0));
}

BRIDGE(b_lookup_stret)
{
    R32(c, objc_lookup_imp(A(c, 0), A(c, 1), 1));
}

BRIDGE(b_lookup_super)
{
    R32(c, lookup_super(A(c, 0), A(c, 1), 0));
}

BRIDGE(b_lookup_super_stret)
{
    R32(c, lookup_super(A(c, 0), A(c, 1), 1));
}

BRIDGE(b_nesting)
{
    struct gthread *t = gthread_current();
    R32(c, t ? (uint32_t)t->depth : 0);
}

BRIDGE(b_escape)
{
    static int warned;
    if (pthread_main_np()) look_left((int)A(c, 1));
    if (!warned++) {
        id exception = objc_from_guest(A(c, 0));
        s32_warn("objc: exception %s is caught across host frames (handler at depth %d, thrown at %d); "
                 "those host frames are abandoned",
                 exception ? object_getClassName(exception) : "nil", (int)A(c, 1),
                 gthread_current() ? gthread_current()->depth : 0);
    }
}

/* What the exception was made with. Its -name and -reason may be the program's, and macOS calls neither while it throws. */
static const char *exception_text(id exception, const char *which)
{
    Ivar at = class_getInstanceVariable([NSException class], which);
    id text = at ? object_getIvar(exception, at) : nil;
    if (!text) return "";
    return gclass_for_host_class(object_getClass(text)) ? object_getClassName(text) : [text UTF8String];
}

BRIDGE(b_note_caught)
{
    char text[400];
    id exception = objc_from_guest(A(c, 0));
    Class class = exception ? object_getClass(exception) : Nil;
    while (class && class != [NSException class]) class = class_getSuperclass(class);
    if (class)
        snprintf(text, sizeof(text), "the exception %s: %s", exception_text(exception, "name"), exception_text(exception, "reason"));
    else
        snprintf(text, sizeof(text), "an object of the class %s", exception ? object_getClassName(exception) : "nil");
    s32_record_note("threw %s", text);
    s32_end_thrown("%s", text);
}

BRIDGE(b_report_uncaught)
{
    id exception = objc_from_guest(A(c, 0));
    fflush(stdout);
    char what[2048];
    if ([exception isKindOfClass:[NSException class]]) {
        snprintf(what, sizeof(what), "uncaught exception '%s', reason: '%s'", [[exception name] UTF8String],
                 [[exception reason] UTF8String]);
    } else {
        snprintf(what, sizeof(what), "uncaught exception of class %s", exception ? object_getClassName(exception) : "nil");
    }
    fprintf(stderr, "*** Terminating app due to %s\n", what);
    fflush(stderr);
    s32_record_crash(what, "objc_exception_throw");
}

void objc_note_exception(id exception)
{
    if ([exception isKindOfClass:[NSException class]]) {
        s32_debug("objc: host exception %s: %s", [[exception name] UTF8String], [[exception reason] UTF8String]);
    }
}

struct hplan {
    int nargs;
    char **htypes;
    char **gtypes;
    uint32_t *goff;
    uint32_t gbytes;
    char *hret;
    char *gret;
    uint32_t hret_size;
    uint32_t gret_size;
    int ret_kind;
    int ret_alignment;
    uint8_t *alignment;
    char *hleaf;
    char *gleaf;
    uint32_t *hsize;
    uint32_t *gsize;
    uint8_t *pointer;
    struct hbuffer *buffers;
    char ret_hleaf;
    char ret_gleaf;
    char gret_code;
    char hret_code;
    char narrow; /* takes a whole number that is shorter in the program */
};

static int narrows(const struct hplan *p, int k)
{
    return (p->hleaf[k] == 'q' || p->hleaf[k] == 'Q') && p->gleaf[k] && strchr("iIlL", p->gleaf[k]) && !p->pointer[k] && !p->alignment[k];
}

/* a buffer a host caller hands to a program's method */
enum { TO_GUEST = 1, FROM_GUEST = 2 };
struct hbuffer {
    int kind, from, way;
    uint32_t hsize, gsize;
};

static const struct {
    const char *selector;
    int arg, kind, from, way;
} host_buffers[] = {
    {"getCharacters:", 0, N_LENGTH, 0, FROM_GUEST},
    {"getCharacters:range:", 0, N_RANGE, 1, FROM_GUEST},
    {"initWithCharacters:length:", 0, N_NUMBER, 1, TO_GUEST},
    {"stringWithCharacters:length:", 0, N_NUMBER, 1, TO_GUEST},
    {"getCString:maxLength:", 0, N_NUMBER, 1, FROM_GUEST},
    {"getCString:maxLength:encoding:", 0, N_NUMBER, 1, FROM_GUEST},
    {"getCString:maxLength:range:remainingRange:", 0, N_NUMBER, 1, FROM_GUEST},
    {"getBytes:maxLength:usedLength:encoding:options:range:remainingRange:", 0, N_NUMBER, 1, FROM_GUEST},
    {"getBytes:", 0, N_LENGTH, 0, FROM_GUEST},
    {"getBytes:length:", 0, N_NUMBER, 1, FROM_GUEST},
    {"getBytes:range:", 0, N_RANGE, 1, FROM_GUEST},
    {"initWithBytes:length:", 0, N_NUMBER, 1, TO_GUEST},
    {"initWithBytes:length:encoding:", 0, N_NUMBER, 1, TO_GUEST},
    {"dataWithBytes:length:", 0, N_NUMBER, 1, TO_GUEST},
    {"appendBytes:length:", 0, N_NUMBER, 1, TO_GUEST},
    {"replaceBytesInRange:withBytes:", 1, N_RANGE, 0, TO_GUEST},
    {"replaceBytesInRange:withBytes:length:", 1, N_NUMBER, 2, TO_GUEST},
    {"read:maxLength:", 0, N_NUMBER, 1, FROM_GUEST},
    {"write:maxLength:", 0, N_NUMBER, 1, TO_GUEST},
    {"encodeBytes:length:", 0, N_NUMBER, 1, TO_GUEST},
    {"encodeBytes:length:forKey:", 0, N_NUMBER, 1, TO_GUEST},
    {"showPackedGlyphs:length:glyphRange:atPoint:font:color:printingAdjustment:", 0, N_NUMBER, 1, TO_GUEST},
    {"menuHasKeyEquivalent:forEvent:target:action:", 2, N_FIXED, 1, FROM_GUEST},
    {"menuHasKeyEquivalent:forEvent:target:action:", 3, N_FIXED, 1, FROM_GUEST},
};

static struct hbuffer buffer_for(const char *selector, int arg, const char *htype, const char *gtype, int nargs)
{
    struct hbuffer b = {N_ONE, 0, TO_GUEST | FROM_GUEST, 1, 1};
    const char *h = otype_skip_qualifiers(htype), *g = otype_skip_qualifiers(gtype);
    if ((*h != '^' && *h != '*') || (*g != '^' && *g != '*') || h[1] == '?') return b;
    for (size_t k = 0; k < sizeof(host_buffers) / sizeof(host_buffers[0]); ++k)
        if (host_buffers[k].arg == arg && !strcmp(host_buffers[k].selector, selector)) {
            b.kind = host_buffers[k].kind;
            b.from = host_buffers[k].from;
            b.way = host_buffers[k].way;
        }
    for (size_t k = 0; b.kind == N_ONE && k < sizeof(array_arguments) / sizeof(array_arguments[0]); ++k)
        if (array_arguments[k].arg == arg && array_arguments[k].kind <= N_LENGTH && !strcmp(array_arguments[k].selector, selector)) {
            b.kind = array_arguments[k].kind;
            b.from = array_arguments[k].from;
            if (array_arguments[k].out_only) b.way = FROM_GUEST;
        }
    int count = keyword_index(selector, "count");
    if (b.kind == N_ONE && count >= 0 && count != arg && count < nargs && *h == '^' && h[1] != 'v') {
        b.kind = N_NUMBER;
        b.from = count;
    }
    if (b.kind == N_ONE) return b;
    if (*htype == 'r') b.way = TO_GUEST;
    if (*h == '^' && h[1] != 'v' && *g == '^' && g[1] != 'v') {
        b.hsize = otype_size(h + 1, 0, NULL);
        b.gsize = otype_size(g + 1, 1, NULL);
        if (!b.hsize || !b.gsize) b.kind = N_ONE;
    }
    return b;
}

static uint32_t buffer_count(const struct hplan *p, const struct hbuffer *b, void **host_args, uint32_t gself)
{
    uint64_t v = 0;
    switch (b->kind) {
    case N_NUMBER:
        memcpy(&v, host_args[b->from], otype_size(p->htypes[b->from], 0, NULL) == 8 ? 8 : 4);
        break;
    case N_RANGE: v = ((const NSRange *)host_args[b->from])->length; break;
    case N_FIXED: v = (uint64_t)b->from; break;
    case N_COUNT: v = [(id)objc_from_guest(gself) count]; break;
    case N_LENGTH: v = [(id)objc_from_guest(gself) length]; break;
    default: v = 1;
    }
    return v > 0x7fffffff ? 0 : (uint32_t)v;
}

static struct hplan *hplan_for(struct gmethod *m)
{
    if (m->plan) return m->plan;
    const char *hparts[48], *gparts[48];
    int hn = otype_method_args(m->host_types ? m->host_types : "v@:", hparts, 48);
    int gn = otype_method_args(m->types ? (const char *)g2h(m->types) : "v@:", gparts, 48);
    struct hplan *p = calloc(1, sizeof(*p));
    p->nargs = (hn < gn ? hn : gn) - 3;
    if (p->nargs < 0) p->nargs = 0;
    p->htypes = calloc((size_t)p->nargs + 1, sizeof(char *));
    p->gtypes = calloc((size_t)p->nargs + 1, sizeof(char *));
    p->goff = calloc((size_t)p->nargs + 1, sizeof(uint32_t));
    p->alignment = calloc((size_t)p->nargs + 1, 1);
    p->hleaf = calloc((size_t)p->nargs + 1, 1);
    p->gleaf = calloc((size_t)p->nargs + 1, 1);
    p->hsize = calloc((size_t)p->nargs + 1, sizeof(uint32_t));
    p->gsize = calloc((size_t)p->nargs + 1, sizeof(uint32_t));
    p->pointer = calloc((size_t)p->nargs + 1, 1);
    p->buffers = calloc((size_t)p->nargs + 1, sizeof(*p->buffers));
    const char *name = m->sel ? (const char *)g2h(m->sel) : "";
    Class owner = m->owner ? (m->owner->shadow ? m->owner->shadow : m->owner->native) : Nil;
    uint32_t offset = 0;
    for (int i = 0; i < p->nargs; ++i) {
        p->htypes[i] = dup_type(hparts[3 + i]);
        p->gtypes[i] = dup_type(gparts[3 + i]);
        p->alignment[i] = (uint8_t)alignment_value(owner, name, i, p->htypes[i]);
        p->buffers[i] = buffer_for(name, i, p->htypes[i], p->gtypes[i], p->nargs);
        p->goff[i] = offset;
        offset += (otype_size(p->gtypes[i], 1, NULL) + 3) & ~3u;
        const char *h = otype_skip_qualifiers(p->htypes[i]);
        p->pointer[i] = (*h == '^' && h[1] != 'v' && h[1] != '?') || p->buffers[i].kind;
        if (!otype_single_leaf(p->htypes[i], 0, &p->hleaf[i], &p->hsize[i]) ||
            !otype_single_leaf(p->gtypes[i], 1, &p->gleaf[i], &p->gsize[i]))
            p->hleaf[i] = p->gleaf[i] = 0;
        if (narrows(p, i)) p->narrow = 1;
    }
    p->gbytes = offset;
    p->hret = dup_type(hn ? hparts[0] : "v");
    p->gret = dup_type(gn ? gparts[0] : "v");
    p->hret_size = otype_size(p->hret, 0, NULL);
    p->gret_size = otype_size(p->gret, 1, NULL);
    p->ret_kind = return_kind(p->gret, p->gret_size);
    p->ret_alignment = !strchr(name, ':') && alignment_value(owner, name, 0, p->hret);
    uint32_t leaf_size;
    if (!otype_single_leaf(p->hret, 0, &p->ret_hleaf, &leaf_size) || leaf_size != p->hret_size ||
        !otype_single_leaf(p->gret, 1, &p->ret_gleaf, &leaf_size) || leaf_size != p->gret_size)
        p->ret_hleaf = p->ret_gleaf = 0;
    p->gret_code = *otype_skip_qualifiers(p->gret);
    p->hret_code = p->hret[0] == 'v' ? 'Q' : *otype_skip_qualifiers(p->hret);
    m->plan = p;
    return p;
}

struct guest_frame {
    uint32_t words[260];
    unsigned count;
    uint32_t hidden;
    uint32_t temps[48];
    uint32_t counts[48];
    void *host_pointers[48];
};

static void build_guest_frame(struct hplan *p, struct gmethod *m, uint32_t gself, void **host_args,
                              struct guest_frame *f)
{
    memset(f->temps, 0, sizeof(f->temps));
    unsigned base = 0;
    f->hidden = 0;
    if (p->ret_kind == R_STRUCT_MEM) {
        f->hidden = gcalloc(1, p->gret_size + 16);
        f->words[base++] = f->hidden;
    }
    f->words[base++] = gself;
    f->words[base++] = m->sel;
    uint8_t *gargs = (uint8_t *)&f->words[base];
    memset(gargs, 0, p->gbytes);
    for (int i = 0; i < p->nargs && i < 48; ++i) {
        f->host_pointers[i] = NULL;
        if (p->hleaf[i] && !p->pointer[i] && !p->alignment[i]) {
            otype_leaf_h2g(p->hleaf[i], host_args[i], p->gleaf[i], gargs + p->goff[i], p->gsize[i]);
            continue;
        }
        const char *h = otype_skip_qualifiers(p->htypes[i]);
        const struct hbuffer *b = &p->buffers[i];
        if (b->kind) {
            uint8_t *host = NULL;
            memcpy(&host, host_args[i], sizeof(host));
            if (host && !h_in_guest(host)) {
                uint32_t n = buffer_count(p, b, host_args, gself), temp = gcalloc(n + 1, b->gsize);
                const char *g = otype_skip_qualifiers(p->gtypes[i]);
                if (b->way & TO_GUEST) {
                    if (b->hsize == b->gsize) memcpy(g2h(temp), host, (size_t)n * b->hsize);
                    else for (uint32_t k = 0; k < n; ++k) otype_h2g(h + 1, host + (size_t)k * b->hsize, g + 1, g2h(temp + k * b->gsize));
                }
                f->temps[i] = temp;
                f->counts[i] = n;
                f->host_pointers[i] = host;
                memcpy(gargs + p->goff[i], &temp, 4);
                continue;
            }
        }
        if (*h == '^' && h[1] != 'v' && h[1] != '?') {
            void *host = NULL;
            memcpy(&host, host_args[i], sizeof(host));
            const char *g = otype_skip_qualifiers(p->gtypes[i]);
            if (host && !h_in_guest(host)) {
                uint32_t gsize = otype_size(g + 1, 1, NULL);
                if (gsize) {
                    uint32_t temp = gcalloc(1, gsize + 16);
                    otype_h2g(h + 1, host, g + 1, g2h(temp));
                    f->temps[i] = temp;
                    f->host_pointers[i] = host;
                    memcpy(gargs + p->goff[i], &temp, 4);
                    continue;
                }
            }
        }
        if (p->alignment[i]) {
            int64_t v = 0;
            uint32_t size = otype_size(p->htypes[i], 0, NULL);
            memcpy(&v, host_args[i], size < sizeof(v) ? size : sizeof(v));
            int32_t g = (int32_t)alignment_to_guest(v);
            memcpy(gargs + p->goff[i], &g, 4);
            continue;
        }
        otype_h2g(p->htypes[i], host_args[i], p->gtypes[i], gargs + p->goff[i]);
    }
    f->count = base + p->gbytes / 4;
}

static void finish_guest_frame(struct hplan *p, struct guest_frame *f)
{
    for (int i = 0; i < p->nargs && i < 48; ++i) {
        if (!f->temps[i]) continue;
        const char *h = otype_skip_qualifiers(p->htypes[i]);
        const char *g = otype_skip_qualifiers(p->gtypes[i]);
        const struct hbuffer *b = &p->buffers[i];
        if (b->kind) {
            uint8_t *host = f->host_pointers[i];
            if ((b->way & FROM_GUEST) && b->hsize == b->gsize) memcpy(host, g2h(f->temps[i]), (size_t)f->counts[i] * b->hsize);
            else if (b->way & FROM_GUEST)
                for (uint32_t k = 0; k < f->counts[i]; ++k) otype_g2h(g + 1, g2h(f->temps[i] + k * b->gsize), h + 1, host + (size_t)k * b->hsize);
        } else if (p->htypes[i][0] != 'r') otype_g2h(g + 1, g2h(f->temps[i]), h + 1, f->host_pointers[i]);
        gfree(f->temps[i]);
    }
}

static void call_method(struct hplan *p, struct gmethod *m, uint32_t gself, void **host_args, void *hret)
{
    struct thread_cache *t = thread_cache(__atomic_load_n(&objc_cache_generation, __ATOMIC_ACQUIRE));
    struct guest_frame *f = t && t->spare_frame ? t->spare_frame : malloc(sizeof(*f));
    if (t && t->spare_frame == f) t->spare_frame = NULL;
    build_guest_frame(p, m, gself, host_args, f);
    uint8_t gret[16] = {0};
    if (p->ret_kind == R_FLOAT) {
        double v = cpu_call_fp(m->imp, f->words, f->count);
        if (p->gret_code == 'f') {
            float x = (float)v;
            memcpy(gret, &x, 4);
        } else {
            memcpy(gret, &v, 8);
        }
    } else {
        uint64_t r = cpu_call(m->imp, f->words, f->count);
        memcpy(gret, &r, 8);
    }
    objc_take_variables(gself);
    finish_guest_frame(p, f);
    if (hret && p->ret_kind != R_VOID) {
        if (p->ret_kind == R_STRUCT_MEM) {
            otype_g2h(p->gret, g2h(f->hidden), p->hret, hret);
        } else if (p->ret_alignment) {
            int32_t g;
            memcpy(&g, gret, 4);
            int64_t v = alignment_to_host(g);
            memcpy(hret, &v, p->hret_size < sizeof(v) ? p->hret_size : sizeof(v));
        } else if (p->ret_hleaf) {
            otype_leaf_g2h(p->ret_gleaf, gret, p->ret_hleaf, hret, p->hret_size);
        } else {
            otype_g2h(p->gret, gret, p->hret, hret);
        }
    }
    if (f->hidden) gfree(f->hidden);
    if (t && !t->spare_frame) t->spare_frame = f;
    else free(f);
}

/* Retina Mode: where AppKit places a window, as the program is told of it. */
static int window_place(SEL sel, uint32_t gself)
{
    static const char *const names[] = {"setFrame:display:", "setFrame:display:animate:", "setFrameOrigin:", "setFrameTopLeftPoint:",
                                        "initWithContentRect:styleMask:backing:defer:", "initWithContentRect:styleMask:backing:defer:screen:",
                                        "windowWillUseStandardFrame:defaultFrame:"};
    static SEL places[7];
    if (!places[6])
        for (int k = 0; k < 7; ++k) places[k] = sel_registerName(names[k]);
    for (int k = 0; k < 7; ++k)
        if (sel == places[k]) return k == 6 ? 2 : is_window(objc_from_guest(gself));
    return 0;
}

static void call_guest_method(struct hplan *p, struct gmethod *m, uint32_t gself, void **host_args, void *hret)
{
    const int lift = s32_display_lift(), place = lift ? window_place(sel_host(m->sel), gself) : 0;
    if (!place || p->nargs < place || p->nargs > 5) {
        call_method(p, m, gself, host_args, hret);
        return;
    }
    NSRect to = {0};
    void *args[5];
    memcpy(args, host_args, (size_t)p->nargs * sizeof(*args));
    memcpy(&to, args[place - 1], otype_size(p->htypes[place - 1], 0, NULL) < sizeof(to) ? sizeof(NSPoint) : sizeof(to));
    to.origin.y += lift;
    args[place - 1] = &to;
    call_method(p, m, gself, args, hret);
    if (place == 2 && hret && p->hret_size == sizeof(NSRect)) ((NSRect *)hret)->origin.y -= lift;
}

static struct umap original_imps;

static struct gmethod *guest_method_for(id self, SEL sel, uint32_t *gself)
{
    uint32_t gsel = sel_guest(sel);
    if (object_isClass(self)) {
        uint32_t gcls = objc_mirror((Class)self);
        *gself = gcls;
        struct gclass *g = gclass_at(gcls);
        if (g && !g->meta) {
            struct gmethod *m = find_cached(g->peer, gsel);
            if (m) return m;
        }
        return objc_host_category_find(self, gsel, 1);
    }
    uint32_t block = twin_guest(self);
    if (block) {
        *gself = block;
        struct gclass *g = gclass_at(gr32(block));
        struct gmethod *m = g ? find_cached(g, gsel) : NULL;
        if (m) {
            objc_fill_variables(self, block, g, sel);
            return m;
        }
    }
    struct gmethod *m = objc_host_category_find(self, gsel, 0);
    if (m) *gself = objc_to_guest(self);
    if (m && !block) objc_fill_plain(self, *gself);
    return m;
}

static struct umap own_cache;

static uint64_t sel_key(SEL sel)
{
    return (uint64_t)(uintptr_t)(void *)sel;
}

static IMP lookup_two_level(struct umap *outer, Class cls, SEL sel, int *found)
{
    uint64_t inner = 0, v = 0;
    *found = umap_get(outer, (uintptr_t)cls, &inner) && umap_get((struct umap *)(uintptr_t)inner, sel_key(sel), &v);
    return (IMP)(uintptr_t)v;
}

static void store_two_level(struct umap *outer, Class cls, SEL sel, IMP imp)
{
    uint64_t inner = 0;
    if (!umap_get(outer, (uintptr_t)cls, &inner)) {
        inner = (uintptr_t)calloc(1, sizeof(struct umap));
        umap_put(outer, (uintptr_t)cls, inner);
    }
    umap_put((struct umap *)(uintptr_t)inner, sel_key(sel), imp ? (uintptr_t)imp : 1);
}

static void flush_own_cache(void)
{
    s32_rlock_lock(&objc_lock);
    for (uint32_t k = 0; k < own_cache.capacity; ++k) {
        if (!own_cache.keys[k]) continue;
        struct umap *inner = (struct umap *)(uintptr_t)own_cache.values[k];
        free(inner->keys);
        free(inner->values);
        free(inner);
    }
    free(own_cache.keys);
    free(own_cache.values);
    memset(&own_cache, 0, sizeof(own_cache));
    s32_rlock_unlock(&objc_lock);
}

static IMP own_imp(Class cls, SEL sel)
{
    int found;
    s32_rlock_lock(&objc_lock);
    IMP imp = lookup_two_level(&own_cache, cls, sel, &found);
    s32_rlock_unlock(&objc_lock);
    if (found) return (uintptr_t)imp == 1 ? NULL : imp;
    imp = NULL;
    unsigned count = 0;
    Method *list = class_copyMethodList(cls, &count);
    for (unsigned k = 0; k < count && !imp; ++k) {
        if (method_getName(list[k]) == sel) imp = method_getImplementation(list[k]);
    }
    free(list);
    s32_rlock_lock(&objc_lock);
    store_two_level(&own_cache, cls, sel, imp);
    s32_rlock_unlock(&objc_lock);
    return imp;
}

static IMP original_for(Class cls, SEL sel)
{
    int found;
    s32_rlock_lock(&objc_lock);
    IMP imp = lookup_two_level(&original_imps, cls, sel, &found);
    s32_rlock_unlock(&objc_lock);
    return found && (uintptr_t)imp != 1 ? imp : NULL;
}

static void remember_original(Class cls, SEL sel, IMP imp)
{
    s32_rlock_lock(&objc_lock);
    store_two_level(&original_imps, cls, sel, imp);
    s32_rlock_unlock(&objc_lock);
}

static int our_imp(IMP imp);

static IMP native_imp_from(Class cls, SEL sel)
{
    for (Class k = cls; k; k = class_getSuperclass(k)) {
        IMP imp = own_imp(k, sel);
        if (!imp) continue;
        if (!our_imp(imp)) return imp;
        IMP original = original_for(k, sel);
        if (original) return original;
    }
    return NULL;
}

IMP objc_native_imp(id self, SEL sel)
{
    Class cls = object_getClass(self);
    struct gclass *g = gclass_for_host_class(cls);
    return native_imp_from(g && g->native ? g->native : cls, sel);
}

static int kvo_is_observed(uint32_t block)
{
    s32_rlock_lock(&objc_lock);
    int found = umap_get(&kvo_blocks, block, NULL);
    s32_rlock_unlock(&objc_lock);
    return found;
}

static int kvo_routes_to_host(uint32_t block, struct gclass *g, uint32_t gsel)
{
    id host = twin_host(block);
    Class cls = host ? object_getClass(host) : Nil;
    if (!cls || !g->shadow || class_getSuperclass(cls) != g->shadow) return 0;
    SEL sel = sel_host(gsel);
    if (sel == @selector(class) || sel == @selector(dealloc)) return 0;
    /* not own_imp: the observing class gains setters as keys are observed, and it forwards a structure's */
    return class_getMethodImplementation(cls, sel) != class_getMethodImplementation(g->shadow, sel);
}

static void note_observed(uint32_t block, int observed)
{
    if (!block) return;
    s32_rlock_lock(&objc_lock);
    int had = umap_get(&kvo_blocks, block, NULL);
    if (observed && !had) {
        umap_put(&kvo_blocks, block, 1);
        __atomic_add_fetch(&kvo_observed, 1, __ATOMIC_RELEASE);
    } else if (!observed && had) {
        umap_del(&kvo_blocks, block);
        __atomic_sub_fetch(&kvo_observed, 1, __ATOMIC_RELEASE);
    }
    s32_rlock_unlock(&objc_lock);
}

/* Foundation calls these two on each object of a key path. A class that has setObservationInfo: would get an exception
   when one of its objects goes away with an observer left. */
static void shadow_add_observer(id self, SEL _cmd, id observer, id property, NSUInteger options, void *context)
{
    IMP imp = objc_native_imp(self, _cmd);
    if (imp) ((void (*)(id, SEL, id, id, NSUInteger, void *))imp)(self, _cmd, observer, property, options, context);
    note_observed(twin_guest(self), [self observationInfo] != NULL);
}

static void shadow_remove_observer(id self, SEL _cmd, id observer, id property)
{
    IMP imp = objc_native_imp(self, _cmd);
    if (imp) ((void (*)(id, SEL, id, id))imp)(self, _cmd, observer, property);
    note_observed(twin_guest(self), [self observationInfo] != NULL);
}

static int repeated_activation(SEL sel, uintptr_t note)
{
    static _Atomic int active;
    static uintptr_t delivered;
    if (sel == @selector(applicationDidBecomeActive:) && note != delivered) {
        static dispatch_once_t once;
        dispatch_once(&once, ^{
            [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidResignActiveNotification object:nil
                                                               queue:nil usingBlock:^(NSNotification *n) { active = 0; }];
        });
        if (active) {
            s32_debug("appkit: not passing on a second activation without a deactivation");
            return 1;
        }
        active = 1;
        [(id)delivered release];
        delivered = (uintptr_t)[(id)note retain];
    }
    return 0;
}

/* a whole number from the system that the program's 32 bits can't hold */
static int too_large(const struct hplan *p, void **args)
{
    for (int k = 0; k < p->nargs; ++k) {
        if (!narrows(p, k)) continue;
        uint32_t guest;
        int64_t host;
        otype_leaf_h2g(p->hleaf[k], args[k], p->gleaf[k], &guest, 4);
        otype_leaf_g2h(p->gleaf[k], &guest, p->hleaf[k], &host, 8);
        if (memcmp(&host, args[k], 8)) return 1;
    }
    return 0;
}

/* the system's code for a method that a category of the program has replaced */
static IMP before_category(id self, SEL sel)
{
    Class cls = object_getClass(self);
    while (cls && !own_imp(cls, sel)) cls = class_getSuperclass(cls);
    return cls && !gclass_for_host_class(cls) ? original_for(cls, sel) : NULL;
}

static uintptr_t shadow_int_imp(id self, SEL _cmd, uintptr_t a0, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                                uintptr_t a4, uintptr_t a5)
{
    struct answer outer;
    IMP answer = answer_begins(self, _cmd, &outer);
    if (answer) {
        uintptr_t result = ((uintptr_t(*)(id, SEL, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t))answer)(
            self, _cmd, a0, a1, a2, a3, a4, a5);
        answer_ends(&outer);
        return result;
    }
    if (repeated_activation(_cmd, a0) || s32_nsopengl_hold(self, _cmd)) return 0;
    uint32_t gself = 0;
    struct gmethod *m = guest_method_for(self, _cmd, &gself);
    if (!m) {
        IMP imp = objc_native_imp(self, _cmd);
        if (!imp) return 0;
        return ((uintptr_t(*)(id, SEL, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t))imp)(
            self, _cmd, a0, a1, a2, a3, a4, a5);
    }
    struct hplan *p = hplan_for(m);
    if (s32_mode_placed && s32_mode_hides(self, _cmd, p->nargs == 1 && p->hleaf[0] == '@' ? (id)a0 : nil)) {
        IMP imp = objc_native_imp(self, _cmd);
        return imp ? ((uintptr_t(*)(id, SEL, uintptr_t, uintptr_t))imp)(self, _cmd, a0, a1) : 0;
    }
    if (objc_trace) fprintf(stderr, "32silicon: objc: host calls guest -[%s %s]\n", object_getClassName(self), sel_getName(_cmd));
    if (_cmd == @selector(webView:decidePolicyForNavigationAction:request:frame:decisionListener:) ||
        _cmd == @selector(webView:decidePolicyForNewWindowAction:request:newFrameName:decisionListener:))
        a1 = (uintptr_t)objc_web_action((id)a1);
    uintptr_t in[6] = {a0, a1, a2, a3, a4, a5};
    void *args[6];
    for (int i = 0; i < 6; ++i) args[i] = &in[i];
    IMP before = p->narrow && too_large(p, args) ? before_category(self, _cmd) : NULL;
    if (before) {
        return ((uintptr_t(*)(id, SEL, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t))before)(
            self, _cmd, a0, a1, a2, a3, a4, a5);
    }
    uint64_t out = 0;
    call_guest_method(p, m, gself, args, &out);
    uintptr_t result = (uintptr_t)host_code_word(p->hret_code, &out);
    if (_cmd == @selector(window:willUseFullScreenPresentationOptions:)) result = s32_unlocked_presentation(result);
    /* AppKit asks a slider's cell for its view while the slider is released, to keep a weak reference to it */
    if (result && _cmd == @selector(controlView) && !((BOOL(*)(id, SEL))objc_msgSend)((id)result, sel_registerName("allowsWeakReference")))
        result = 0;
    if (!result && _cmd == @selector(makeBackingLayer)) {
        /* AppKit stops the program at nil, which Unity 5 answers when it draws with OpenGL */
        IMP imp = [self isKindOfClass:[NSView class]] ? objc_native_imp(self, _cmd) : NULL;
        if (imp) result = ((uintptr_t(*)(id, SEL))imp)(self, _cmd);
    }
    return result;
}

/* for ... in over a collection of the program's own: extra[0..2] keep its extra words, extra[4] its mutation count */
static NSUInteger shadow_enumerate(id self, SEL _cmd, NSFastEnumerationState *state, id __unsafe_unretained *buffer, NSUInteger length)
{
    uint32_t gself = 0;
    struct gmethod *m = guest_method_for(self, _cmd, &gself);
    if (!m || original_code(m->imp)) {
        IMP imp = objc_native_imp(self, _cmd);
        return imp ? ((NSUInteger(*)(id, SEL, NSFastEnumerationState *, id __unsafe_unretained *, NSUInteger))imp)(self, _cmd, state, buffer, length) : 0;
    }
    uint32_t room = (uint32_t)(length ? length : 1), gstate = gcalloc(1, 32 + 4 * room), gbuffer = gstate + 32;
    gw32(gstate, (uint32_t)state->state);
    memcpy(g2h(gstate + 12), state->extra, 20);
    const uint32_t args[] = {gself, m->sel, gstate, gbuffer, (uint32_t)length};
    uint32_t n = (uint32_t)cpu_call(m->imp, args, 5), items = gr32(gstate + 4), changes = gr32(gstate + 8);
    state->state = gr32(gstate);
    memcpy(state->extra, g2h(gstate + 12), 20);
    state->extra[4] = changes ? gr32(changes) : 0;
    state->mutationsPtr = &state->extra[4];
    if (!items) n = 0;
    id __unsafe_unretained *out = n <= length ? buffer : [[NSMutableData dataWithLength:n * sizeof(id)] mutableBytes];
    for (uint32_t k = 0; k < n; ++k) out[k] = objc_from_guest(gr32(items + 4 * k));
    state->itemsPtr = out;
    gfree(gstate);
    return n;
}

@interface NSView (S32DisplaySteps)
- (void)_recursiveDisplayRectIfNeededIgnoringOpacity:(NSRect)rect isVisibleRect:(BOOL)visible rectIsVisibleRectForView:(NSView *)view topView:(BOOL)top;
- (void)_recursiveDisplayAllDirtyWithLockFocus:(BOOL)lock visRect:(NSRect)rect;
- (void)_drawRect:(NSRect)rect clip:(BOOL)clip;
- (NSRect)_dirtyRect;
@end

/* the steps AppKit of 10.6 took to a view's drawRect:, which programs override though they are private */
enum { STEP_IF_NEEDED, STEP_ALL_DIRTY, STEP_LOCK, STEP_DRAW };

struct displaying {
    NSView *view;
    int next;
    NSRect rect, visible;
    struct hplan *p;
    struct gmethod *m;
    uint32_t gself;
    void **args, *hret;
};

static __thread struct displaying *displaying;

static int overrides(id view, SEL sel)
{
    uint32_t unused = 0;
    return guest_method_for(view, sel, &unused) != NULL;
}

static void draw_locked(struct displaying *d)
{
    NSView *view = d->view;
    int bracket = focus_bracket != view && overrides(view, @selector(lockFocus));
    id outer = focus_bracket;
    if (bracket) {
        static Class logged;
        if (logged != object_getClass(view)) {
            logged = object_getClass(view);
            s32_debug("appkit: %s overrides lockFocus; it gets lockFocus and unlockFocus around drawRect:, as on 10.6",
                      object_getClassName(view));
        }
        focus_bracket = view;
        ((void (*)(id, SEL))objc_msgSend)(view, @selector(lockFocus));
    }
    d->next = STEP_DRAW;
    if (overrides(view, @selector(_drawRect:clip:))) [view _drawRect:d->rect clip:!NSContainsRect(d->rect, d->visible)];
    else call_guest_method(d->p, d->m, d->gself, d->args, d->hret);
    if (bracket) {
        if (overrides(view, @selector(unlockFocus))) ((void (*)(id, SEL))objc_msgSend)(view, @selector(unlockFocus));
        focus_bracket = outer;
    }
}

static void display_step(struct displaying *d)
{
    NSView *view = d->view;
    switch (d->next) {
    case STEP_IF_NEEDED:
        d->next = STEP_ALL_DIRTY;
        if (overrides(view, @selector(_recursiveDisplayRectIfNeededIgnoringOpacity:isVisibleRect:rectIsVisibleRectForView:topView:))) {
            [view _recursiveDisplayRectIfNeededIgnoringOpacity:d->visible isVisibleRect:YES
                                      rectIsVisibleRectForView:view.window.contentView.superview topView:NO];
            return;
        }
        /* fall through */
    case STEP_ALL_DIRTY:
        d->next = STEP_LOCK;
        if (NSContainsRect(d->rect, d->visible) && overrides(view, @selector(_recursiveDisplayAllDirtyWithLockFocus:visRect:))) {
            [view _recursiveDisplayAllDirtyWithLockFocus:YES visRect:d->visible];
            return;
        }
        /* fall through */
    case STEP_LOCK:
        draw_locked(d);
        return;
    default:
        call_guest_method(d->p, d->m, d->gself, d->args, d->hret);
    }
}

/* the program's method called super */
static int display_continues(NSView *view, int next)
{
    struct displaying *d = displaying;
    if (!d || d->view != view || d->next != next) return 0;
    display_step(d);
    return 1;
}

@implementation NSView (S32DisplayStepsOfSuper)
- (void)s32_displayIfNeeded:(NSRect)rect isVisibleRect:(BOOL)visible rectIsVisibleRectForView:(NSView *)view topView:(BOOL)top
{
    if (!display_continues(self, STEP_ALL_DIRTY))
        [self _recursiveDisplayRectIfNeededIgnoringOpacity:rect isVisibleRect:visible rectIsVisibleRectForView:view topView:top];
}

- (void)s32_displayAllDirty:(BOOL)lock visRect:(NSRect)rect
{
    if (!display_continues(self, STEP_LOCK)) [self _recursiveDisplayAllDirtyWithLockFocus:lock visRect:rect];
}

- (void)s32_drawRect:(NSRect)rect clip:(BOOL)clip
{
    if (!display_continues(self, STEP_DRAW)) [self _drawRect:rect clip:clip];
}

/* a view counted as drawn once all steps were done */
- (BOOL)s32_guestNeedsDisplay { return displaying && displaying->view == self ? YES : [self needsDisplay]; }
- (NSRect)s32_guestDirtyRect { return displaying && displaying->view == self ? displaying->rect : [self _dirtyRect]; }
@end

static void call_drawing(struct hplan *p, struct gmethod *m, uint32_t gself, id self, SEL sel, void **args, void *hret)
{
    if (sel != @selector(drawRect:) || p->nargs != 1 || ![self isKindOfClass:[NSView class]] ||
        (displaying && displaying->view == self)) {
        call_guest_method(p, m, gself, args, hret);
        return;
    }
    struct s32_drawing draws = {0};
    const NSRect rect = *(NSRect *)args[0];
    s32_window_surface_view_draws(self, rect);
    s32_drawing_begin(&draws, self);
    struct displaying now = {self, STEP_IF_NEEDED, rect, [self visibleRect], p, m, gself, args, hret}, *outer = displaying;
    displaying = &now;
    @try {
        display_step(&now);
    } @finally {
        displaying = outer;
        if (draws.view) s32_drawing_end(&draws);
    }
}

static void shadow_forward_invocation(id self, SEL _cmd, NSInvocation *invocation)
{
    SEL sel = [invocation selector];
    struct answer outer;
    IMP answer = answer_begins(self, sel, &outer);
    if (answer) {
        [invocation invokeUsingIMP:answer];
        answer_ends(&outer);
        return;
    }
    uint32_t gself = 0;
    struct gmethod *m = guest_method_for(self, sel, &gself);
    if (!m || objc_is_forwarder(m->imp)) {
        struct gmethod *custom = guest_method_for(self, _cmd, &gself);
        if (custom) {
            const uint32_t args[] = {gself, custom->sel, objc_to_guest(invocation)};
            cpu_call(custom->imp, args, 3);
            return;
        }
        IMP imp = objc_native_imp(self, _cmd);
        if (imp) ((void (*)(id, SEL, NSInvocation *))imp)(self, _cmd, invocation);
        else [self doesNotRecognizeSelector:sel];
        return;
    }
    if (s32_mode_placed && s32_mode_hides(self, sel, nil)) {
        IMP imp = objc_native_imp(self, sel);
        if (imp) {
            [invocation invokeUsingIMP:imp];
            return;
        }
    }
    struct hplan *p = hplan_for(m);
    NSMethodSignature *signature = [invocation methodSignature];
    if (objc_trace) fprintf(stderr, "32silicon: objc: host invokes guest -[%s %s]\n", object_getClassName(self), sel_getName(sel));
    void *args[48];
    size_t offsets[48], room = 0;
    for (int i = 0; i < p->nargs && i < 48; ++i) {
        offsets[i] = room;
        room += (otype_size(p->htypes[i], 0, NULL) + 79) & ~(size_t)63;
    }
    uint8_t *storage = calloc(1, room + 64);
    for (int i = 0; i < p->nargs && i < 48; ++i) {
        args[i] = storage + offsets[i];
        if ((NSUInteger)(i + 2) < [signature numberOfArguments]) [invocation getArgument:args[i] atIndex:(NSInteger)i + 2];
    }
    NSUInteger length = [signature methodReturnLength];
    void *hret = calloc(1, length + 16);
    call_drawing(p, m, gself, self, sel, args, hret);
    if (length) [invocation setReturnValue:hret];
    free(hret);
    free(storage);
}

static void shadow_dealloc(id self, SEL _cmd)
{
    uint32_t gself = 0;
    int done = take_finished(self);
    if (done) s32_debug("objc: freeing %s %p, which its program had already sent dealloc", object_getClassName(self), self);
    struct gmethod *m = done ? NULL : guest_method_for(self, _cmd, &gself);
    id outer = releasing;
    struct leaving l = {.object = self, .outer = leaving};
    releasing = self;
    leaving = &l;
    @try {
        if (m) {
            const uint32_t args[] = {gself, m->sel};
            cpu_call(m->imp, args, 2);
        } else {
            IMP imp = objc_native_imp(self, _cmd);
            if (imp && !leave(self, imp)) ((void (*)(id, SEL))imp)(self, _cmd);
        }
    } @finally {
        releasing = outer;
        leaving = l.outer;
    }
    if (l.moment) {
        s32_rlock_lock(&objc_lock);
        l.moment->over = 1;
        l.detached = l.moment->detached;
        l.block = l.moment->block;
        s32_rlock_unlock(&objc_lock);
        let_go(l.moment);
    }
    if (!l.detached) l.block = twin_detach(self);
    if (__atomic_load_n(&kvo_observed, __ATOMIC_ACQUIRE)) note_observed(l.block, 0);
    if (l.block) twin_free(l.block);
}

static void shadow_initialize(Class self, SEL _cmd)
{
    struct gclass *g = gclass_at(objc_mirror(self));
    if (g && !g->meta) gclass_ensure_initialized(g);
}

static uint32_t keyed_ivar(id self, NSString *key, uint32_t *block, const char **type)
{
    *block = twin_guest(self);
    struct gclass *g = *block ? gclass_at(gr32(*block)) : NULL;
    const char *text = [key UTF8String];
    if (!g || !text || ![object_getClass(self) accessInstanceVariablesDirectly]) return 0;
    char name[256];
    for (int k = 0; k < 4; ++k) {
        snprintf(name, sizeof(name), k == 1 ? "_is%s" : k == 3 ? "is%s" : k ? "%s" : "_%s", text);
        if (k & 1) {
            char *first = name + (k == 1 ? 3 : 2);
            *first = (char)toupper((unsigned char)*first);
        }
        uint32_t encoding = 0, ivar = gclass_find_ivar(g, name, &encoding);
        if (ivar && encoding) {
            *type = otype_skip_qualifiers(g2h(encoding));
            return ivar;
        }
    }
    return 0;
}

/* a nib sets an outlet without keeping it; setValue:forKey: keeps the new value */
static __thread id connecting;
static IMP connect_outlet;

static void connect_from_nib(id self, SEL _cmd)
{
    id outer = connecting;
    connecting = [self source];
    @try {
        ((void (*)(id, SEL))connect_outlet)(self, _cmd);
    } @finally {
        connecting = outer;
    }
}

static void watch_nib_outlets(void)
{
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        Method m = class_getInstanceMethod(objc_getClass("NSNibOutletConnector"), sel_registerName("establishConnection"));
        if (m) connect_outlet = method_setImplementation(m, (IMP)connect_from_nib);
    });
}

static NSValue *boxed_struct(const char *type, const void *guest)
{
    const float *f = guest;
    const uint32_t *u = guest;
    if (!strncmp(type, "{_NSPoint", 9) || !strncmp(type, "{CGPoint", 8)) return [NSValue valueWithPoint:NSMakePoint(f[0], f[1])];
    if (!strncmp(type, "{_NSSize", 8) || !strncmp(type, "{CGSize", 7)) return [NSValue valueWithSize:NSMakeSize(f[0], f[1])];
    if (!strncmp(type, "{_NSRect", 8) || !strncmp(type, "{CGRect", 7)) return [NSValue valueWithRect:NSMakeRect(f[0], f[1], f[2], f[3])];
    if (!strncmp(type, "{_NSRange", 9)) return [NSValue valueWithRange:NSMakeRange(u[0], u[1])];
    return nil;
}

static int unbox_struct(const char *type, id value, void *guest)
{
    float *f = guest;
    uint32_t *u = guest;
    if (![value isKindOfClass:[NSValue class]] || !boxed_struct(type, guest)) return 0;
    if (!strncmp(type, "{_NSRange", 9)) {
        NSRange r = [value rangeValue];
        u[0] = (uint32_t)r.location;
        u[1] = (uint32_t)r.length;
    } else if (strstr(type, "Rect") && strstr(type, "Rect") < strchr(type, '=')) {
        NSRect r = [value rectValue];
        f[0] = (float)r.origin.x, f[1] = (float)r.origin.y, f[2] = (float)r.size.width, f[3] = (float)r.size.height;
    } else if (type[1] == '_' ? type[4] == 'P' : type[3] == 'P') {
        NSPoint p = [value pointValue];
        f[0] = (float)p.x, f[1] = (float)p.y;
    } else {
        NSSize z = [value sizeValue];
        f[0] = (float)z.width, f[1] = (float)z.height;
    }
    return 1;
}

static int set_keyed_ivar(id self, id value, NSString *key)
{
    uint32_t block;
    const char *type = NULL;
    uint32_t ivar = keyed_ivar(self, key, &block, &type);
    if (!ivar) return 0;
    uint32_t at = block + gr32(ivar + 8);
    if (*type == '@') {
        if (connecting == self) {
            gw32(at, objc_to_guest(value));
            return 1;
        }
        id old = objc_from_guest(gr32(at));
        gw32(at, objc_to_guest([value retain]));
        [old autorelease];
        return 1;
    }
    if (!strchr("cCsSiIlLqQfdB{", *type)) return 0;
    if (!value) {
        [self setNilValueForKey:key];
        return 1;
    }
    float f = 0;
    double d = 0;
    switch (*type) {
    case 'c': gw8(at, (uint8_t)[value charValue]); break;
    case 'C': case 'B': gw8(at, [value unsignedCharValue]); break;
    case 's': gw16(at, (uint16_t)[value shortValue]); break;
    case 'S': gw16(at, [value unsignedShortValue]); break;
    case 'i': case 'l': gw32(at, (uint32_t)[value intValue]); break;
    case 'I': case 'L': gw32(at, [value unsignedIntValue]); break;
    case 'q': gw64(at, (uint64_t)[value longLongValue]); break;
    case 'Q': gw64(at, [value unsignedLongLongValue]); break;
    case 'f': f = [value floatValue]; memcpy(g2h(at), &f, 4); break;
    case 'd': d = [value doubleValue]; memcpy(g2h(at), &d, 8); break;
    default: return unbox_struct(type, value, g2h(at));
    }
    return 1;
}

static void shadow_set_undefined(id self, SEL _cmd, id value, NSString *key)
{
    if (set_keyed_ivar(self, value, key)) return;
    uint32_t gself = 0;
    struct gmethod *m = guest_method_for(self, _cmd, &gself);
    if (m) {
        call_guest_method(hplan_for(m), m, gself, (void *[]){&value, &key}, NULL);
        return;
    }
    IMP imp = objc_native_imp(self, _cmd);
    if (imp) ((void (*)(id, SEL, id, NSString *))imp)(self, _cmd, value, key);
}

static id shadow_get_undefined(id self, SEL _cmd, NSString *key)
{
    uint32_t block;
    const char *type = NULL;
    uint32_t ivar = keyed_ivar(self, key, &block, &type), at = ivar ? block + gr32(ivar + 8) : 0;
    float f;
    double d;
    if (ivar) switch (*type) {
    case '@': return objc_from_guest(gr32(at));
    case 'c': return [NSNumber numberWithChar:(char)gr8(at)];
    case 'C': return [NSNumber numberWithUnsignedChar:(unsigned char)gr8(at)];
    case 'B': return [NSNumber numberWithBool:gr8(at)];
    case 's': return [NSNumber numberWithShort:(short)gr16(at)];
    case 'S': return [NSNumber numberWithUnsignedShort:gr16(at)];
    case 'i': case 'l': return [NSNumber numberWithInt:(int)gr32(at)];
    case 'I': case 'L': return [NSNumber numberWithUnsignedInt:gr32(at)];
    case 'q': return [NSNumber numberWithLongLong:(long long)gr64(at)];
    case 'Q': return [NSNumber numberWithUnsignedLongLong:gr64(at)];
    case 'f': memcpy(&f, g2h(at), 4); return [NSNumber numberWithFloat:f];
    case 'd': memcpy(&d, g2h(at), 8); return [NSNumber numberWithDouble:d];
    case '{': {
        NSValue *value = boxed_struct(type, g2h(at));
        if (value) return value;
    }
    }
    uint32_t gself = 0;
    struct gmethod *m = guest_method_for(self, _cmd, &gself);
    if (m) {
        id found = nil;
        call_guest_method(hplan_for(m), m, gself, (void *[]){&key}, &found);
        return found;
    }
    IMP imp = objc_native_imp(self, _cmd);
    return imp ? ((id(*)(id, SEL, NSString *))imp)(self, _cmd, key) : nil;
}

static void shadow_outlet_setter(id self, SEL _cmd, id value)
{
    const char *name = sel_getName(_cmd);
    size_t length = strlen(name);
    if (length < 5) return;
    char key[256];
    snprintf(key, sizeof(key), "%.*s", (int)(length - 4), name + 3);
    key[0] = (char)tolower((unsigned char)key[0]);
    set_keyed_ivar(self, value, [NSString stringWithUTF8String:key]);
}

/* a class of the program without a setter seems to have one, for the host's nib loading and key-value coding only */
int s32_outlet_setter(id target, Class cls, SEL sel)
{
    return target != connecting && class_getMethodImplementation(cls, sel) == (IMP)shadow_outlet_setter;
}

static void add_outlet_setter(Class cls, struct gclass *rec, Class parent, const char *key)
{
    if (!*key) return;
    char selector[256];
    snprintf(selector, sizeof(selector), "set%c%s:", toupper((unsigned char)*key), key + 1);
    SEL sel = sel_registerName(selector);
    if (gclass_find(rec, sel_guest(sel)) || objc_find_method_quietly(parent, sel)) return;
    class_addMethod(cls, sel, (IMP)shadow_outlet_setter, "v@:@");
}

static void add_outlet_setters(Class cls, struct gclass *rec, Class parent)
{
    uint32_t list = rec->ivars;
    uint32_t count = list ? gr32(list) : 0;
    if (count) watch_nib_outlets();
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t name = gr32(list + 4 + 12 * k), type = gr32(list + 8 + 12 * k);
        if (!name || !type || *(const char *)g2h(type) != '@') continue;
        const char *key = g2h(name);
        if (*key == '_') add_outlet_setter(cls, rec, parent, key);
        add_outlet_setter(cls, rec, parent, *key == '_' ? key + 1 : key);
    }
}

static int integer_shaped(const char *types)
{
    const char *parts[48];
    int n = otype_method_args(types, parts, 48);
    if (n < 3 || n > 9) return 0;
    const char *r = otype_skip_qualifiers(parts[0]);
    if (*r != 'v' && !otype_integer_class(r)) return 0;
    for (int k = 3; k < n; ++k) {
        if (!otype_integer_class(parts[k])) return 0;
    }
    return 1;
}

static IMP forwarding_imp(const char *types)
{
#if defined(__x86_64__)
    if (otype_is_struct(types) && otype_size(types, 0, NULL) > 16) return (IMP)_objc_msgForward_stret;
#else
    (void)types;
#endif
    return _objc_msgForward;
}

/* key-value observing wraps a setter and expects an imp that runs it: one that forwards is seen by the observing class's
   own forwardInvocation:, which tells the observers a second time or loses the method. libffi makes an imp for any types */
static struct smap setter_imps;
static struct umap setter_imp_set;

/* NULL for a union, which libffi cannot describe; an array inside a structure is laid out and passed as its elements are */
static ffi_type *ffi_for(const char **types)
{
    const char *t = otype_skip_qualifiers(*types);
    *types = otype_next(t);
    unsigned long repeat = 1;
    switch (*t) {
    case 'v': return &ffi_type_void;
    case 'c': return &ffi_type_sint8;
    case 'C': case 'B': return &ffi_type_uint8;
    case 's': return &ffi_type_sint16;
    case 'S': return &ffi_type_uint16;
    case 'i': case 'l': return &ffi_type_sint32;
    case 'I': case 'L': return &ffi_type_uint32;
    case 'q': return &ffi_type_sint64;
    case 'Q': return &ffi_type_uint64;
    case 'f': return &ffi_type_float;
    case 'd': return &ffi_type_double;
    case 'D': return &ffi_type_longdouble;
    case '@': case '#': case ':': case '*': case '^': case '?': return &ffi_type_pointer;
    case '[':
        repeat = strtoul(t + 1, (char **)&t, 10);
        break;
    case '{':
        t += strcspn(t, "=}");
        if (*t == '=') ++t;
        break;
    default: return NULL;
    }
    ffi_type *members[64];
    unsigned count = 0;
    while (*t && *t != '}' && *t != ']' && count < 64) {
        if (*t == '"') {
            t += 1 + strcspn(t + 1, "\"");
            if (*t) ++t;
        } else if (!(members[count++] = ffi_for(&t))) {
            return NULL;
        }
    }
    if (!count || !repeat || count * repeat > 4096 || (*t != '}' && *t != ']')) return NULL;
    ffi_type *made = calloc(1, sizeof(*made));
    made->type = FFI_TYPE_STRUCT;
    made->elements = calloc(count * repeat + 1, sizeof(*made->elements));
    for (unsigned k = 0; k < count * repeat; ++k) made->elements[k] = members[k % count];
    return made;
}

static void setter_call(ffi_cif *cif, void *ret, void **args, void *data)
{
    static const char prefix[] = "_original_";
    id self = *(id *)args[0];
    SEL sel = *(SEL *)args[1];
    const char *name = sel_getName(sel);
    /* key-value observing runs a setter it has no code of its own for, such as one taking a structure of the program's,
       under its name with this prefix, whether or not the program has a method of that name too */
    if (!strncmp(name, prefix, sizeof(prefix) - 1)) sel = sel_registerName(name + sizeof(prefix) - 1);
    struct answer outer;
    IMP answer = answer_begins(self, sel, &outer);
    if (answer) {
        ffi_call(cif, FFI_FN(answer), ret, args);
        answer_ends(&outer);
        return;
    }
    uint32_t gself = 0;
    struct gmethod *m = guest_method_for(self, sel, &gself);
    if (!m || (s32_mode_placed && s32_mode_hides(self, sel, nil))) {
        IMP imp = objc_native_imp(self, sel);
        if (imp) ffi_call(cif, FFI_FN(imp), ret, args);
        return;
    }
    if (objc_trace) fprintf(stderr, "32silicon: objc: host calls guest -[%s %s]\n", object_getClassName(self), sel_getName(sel));
    call_guest_method(hplan_for(m), m, gself, args + 2, NULL);
}

/* an imp for a method such as observing wraps (void, one argument, named set... or _set...), or NULL to forward it */
static IMP setter_imp(SEL sel, const char *types)
{
    const char *name = sel_getName(sel), *colon = strchr(name, ':'), *parts[4];
    if (strncmp(name + (*name == '_'), "set", 3) || !colon || colon[1] || otype_method_args(types, parts, 4) != 4 ||
        *otype_skip_qualifiers(parts[0]) != 'v')
        return NULL;
    char argument[1024];
    otype_copy(parts[3], argument, sizeof(argument));
    pack_bit_fields(argument);
    s32_rlock_lock(&objc_lock);
    void *code = smap_get(&setter_imps, argument);
    if (!code) {
        ffi_cif *cif = calloc(1, sizeof(*cif));
        ffi_type **list = calloc(3, sizeof(*list));
        const char *t = argument;
        list[0] = list[1] = &ffi_type_pointer;
        /* an array parameter is a pointer */
        list[2] = *otype_skip_qualifiers(t) == '[' ? &ffi_type_pointer : ffi_for(&t);
        ffi_closure *closure = NULL;
        if (list[2] && ffi_prep_cif(cif, FFI_DEFAULT_ABI, 3, &ffi_type_void, list) == FFI_OK)
            closure = ffi_closure_alloc(sizeof(*closure), &code);
        if (closure && ffi_prep_closure_loc(closure, cif, setter_call, NULL, code) == FFI_OK) {
            smap_put(&setter_imps, argument, code);
            umap_put(&setter_imp_set, (uintptr_t)code, 1);
        } else {
            if (closure) ffi_closure_free(closure);
            free(list);
            free(cif);
            code = NULL;
        }
    }
    s32_rlock_unlock(&objc_lock);
    return (IMP)code;
}

struct replacement {
    struct gmethod *method;
    Class cls;
    SEL sel;
};

/* the code of a system method that the program has replaced, as the system calls it: in this class, whatever the classes
   below it have for the message */
static void replaced_call(ffi_cif *cif, void *ret, void **args, void *data)
{
    const struct replacement *r = data;
    struct gmethod *m = r->method;
    id self = *(id *)args[0];
    struct answer outer;
    IMP answer = answer_begins(self, r->sel, &outer);
    if (answer) {
        ffi_call(cif, FFI_FN(answer), ret, args);
        answer_ends(&outer);
        return;
    }
    struct hplan *p = hplan_for(m);
    IMP code = original_code(m->imp);
    if (!code && (objc_is_forwarder(m->imp) || (s32_mode_placed && s32_mode_hides(self, r->sel, p->nargs == 1 && p->hleaf[0] == '@' ? *(id *)args[2] : nil)))) {
        code = original_for(r->cls, r->sel);
        if (!code) code = class_getMethodImplementation(class_getSuperclass(r->cls), r->sel);
    }
    if (!code && p->narrow && too_large(p, args + 2)) code = original_for(r->cls, r->sel);
    if (code) {
        ffi_call(cif, FFI_FN(code), ret, args);
        return;
    }
    if (objc_trace) fprintf(stderr, "32silicon: objc: host calls guest -[%s %s]\n", object_getClassName(self), sel_getName(r->sel));
    uint32_t gself = object_isClass(self) ? objc_mirror((Class)self) : twin_guest(self);
    if (!gself) gself = objc_to_guest(self);
    const unsigned short kind = cif->rtype->type;
    uint64_t room[8] = {0}, *out = cif->rtype->size > sizeof(room) ? calloc(1, cif->rtype->size) : room;
    call_drawing(p, m, gself, self, r->sel, args + 2, out);
    if (kind == FFI_TYPE_STRUCT || kind == FFI_TYPE_FLOAT || kind == FFI_TYPE_DOUBLE || kind == FFI_TYPE_LONGDOUBLE)
        memcpy(ret, out, cif->rtype->size);
    else if (kind != FFI_TYPE_VOID) *(ffi_arg *)ret = (ffi_arg)host_code_word(p->hret_code, out);
    if (out != room) free(out);
}

/* NULL for a method with a union, or one that the program forwards */
static IMP replaced_imp(Class cls, struct gmethod *m, SEL sel)
{
    const char *parts[48];
    int count = objc_is_forwarder(m->imp) ? 0 : otype_method_args(m->host_types, parts, 48);
    if (count < 3) return NULL;
    ffi_cif *cif = calloc(1, sizeof(*cif));
    ffi_type **list = calloc((size_t)count, sizeof(*list));
    for (int k = 0; k < count; ++k) {
        char type[1024];
        const char *t = type;
        otype_copy(parts[k], type, sizeof(type));
        pack_bit_fields(type);
        list[k] = k && *otype_skip_qualifiers(t) == '[' ? &ffi_type_pointer : ffi_for(&t);
        if (!list[k]) count = 0;
    }
    void *code = NULL;
    ffi_closure *closure = NULL;
    struct replacement *r = calloc(1, sizeof(*r));
    *r = (struct replacement){m, cls, sel};
    if (count && ffi_prep_cif(cif, FFI_DEFAULT_ABI, (unsigned)count - 1, list[0], list + 1) == FFI_OK)
        closure = ffi_closure_alloc(sizeof(*closure), &code);
    if (closure && ffi_prep_closure_loc(closure, cif, replaced_call, r, code) == FFI_OK) {
        s32_rlock_lock(&objc_lock);
        umap_put(&setter_imp_set, (uintptr_t)code, 1);
        s32_rlock_unlock(&objc_lock);
        return (IMP)code;
    }
    if (closure) ffi_closure_free(closure);
    free(list);
    free(cif);
    free(r);
    return NULL;
}

static int is_setter_imp(IMP imp)
{
    s32_rlock_lock(&objc_lock);
    int found = umap_get(&setter_imp_set, (uintptr_t)imp, NULL);
    s32_rlock_unlock(&objc_lock);
    return found;
}

static Protocol *__unsafe_unretained *host_protocols;
static unsigned host_protocol_count;

static int type_category(const char *t)
{
    t = otype_skip_qualifiers(t);
    switch (*t) {
    case '@': case '#': return 1;
    case ':': return 2;
    case '^': case '*': case '?': return 3;
    case 'f': case 'd': case 'D': return 5;
    case '{': case '(': case '[': return 6;
    case 'v': return 7;
    default: return 4;
    }
}

int types_compatible(const char *host, const char *guest)
{
    const char *h[48], *g[48];
    int hn = otype_method_args(host, h, 48), gn = otype_method_args(guest, g, 48);
    if (hn != gn) return 0;
    for (int k = 0; k < hn; ++k) {
        int a = type_category(h[k]), b = type_category(g[k]);
        if (a != b) return 0;
        if (a == 6) {
            uint32_t hs = otype_size(h[k], 0, NULL), gs = otype_size(g[k], 1, NULL);
            if ((hs == 0) != (gs == 0)) return 0;
        }
    }
    return 1;
}

/* today's protocols use many names a program may have given methods of its own, with other structures */
static int structs_match(const char *host, const char *guest)
{
    const char *h[48], *g[48];
    int n = otype_method_args(host, h, 48);
    otype_method_args(guest, g, 48);
    for (int k = 0; k < n; ++k) {
        char htype[1024], gtype[1024];
        if (type_category(h[k]) != 6) continue;
        otype_copy(h[k], htype, sizeof(htype));
        otype_copy(g[k], gtype, sizeof(gtype));
        if (!otype_structs_match(htype, gtype)) return 0;
    }
    return 1;
}

static const char *protocol_types(SEL sel, BOOL instance, const char *guest)
{
    if (!host_protocols) host_protocols = objc_copyProtocolList(&host_protocol_count);
    for (unsigned k = 0; k < host_protocol_count; ++k) {
        for (int required = 1; required >= 0; --required) {
            struct objc_method_description d = protocol_getMethodDescription(host_protocols[k], sel, required, instance);
            if (d.name && d.types && types_compatible(d.types, guest) && structs_match(d.types, guest)) return d.types;
        }
    }
    return NULL;
}

Method objc_find_method_quietly(Class cls, SEL sel)
{
    for (Class c = cls; c; c = class_getSuperclass(c)) {
        unsigned count = 0;
        Method *list = class_copyMethodList(c, &count);
        Method found = NULL;
        for (unsigned k = 0; k < count && !found; ++k) {
            if (method_getName(list[k]) == sel) found = list[k];
        }
        free(list);
        if (found) return found;
    }
    return NULL;
}

static __thread int forwarding_represented;

static void represented_url_imp(id self, SEL _cmd, NSURL *url)
{
    Class c = object_getClass(self);
    while (c && own_imp(c, _cmd) != (IMP)represented_url_imp) c = class_getSuperclass(c);
    IMP original = c ? class_getMethodImplementation(class_getSuperclass(c), _cmd) : NULL;
    if (original) ((void (*)(id, SEL, NSURL *))original)(self, _cmd, url);
    if (forwarding_represented) return;
    forwarding_represented = 1;
    NSString *path = [url isFileURL] ? [url path] : nil;
    @try {
        [(NSWindow *)self setRepresentedFilename:path ? path : @""];
    } @finally {
        forwarding_represented = 0;
    }
}

static void install_window_hooks(Class target, SEL sel)
{
    if (class_isMetaClass(target) || sel != @selector(setRepresentedFilename:)) return;
    if (![target isSubclassOfClass:[NSWindow class]]) return;
    if (own_imp(target, @selector(setRepresentedURL:))) return;
    class_addMethod(target, @selector(setRepresentedURL:), (IMP)represented_url_imp, "v@:@");
}

/* A method that the program has turned into the forwarder is one that the host has to forward as well. */
void objc_implementation_changed(struct gmethod *m, uint32_t old)
{
    Class target = m->owner ? m->owner->shadow : Nil;
    if (!target || objc_is_forwarder(old) == objc_is_forwarder(m->imp)) return;
    if (objc_is_forwarder(m->imp) && m->host_types)
        class_replaceMethod(target, sel_host(m->sel), forwarding_imp(m->host_types), m->host_types);
    else objc_install_method(target, m, class_getSuperclass(target), 1);
}

/* class_addMethod takes any types, and programs give some that leave the arguments out */
static int takes_all_arguments(const char *name, const char *types)
{
    const char *args[48];
    int count = 2;
    for (; *name; ++name) count += *name == ':';
    return otype_method_args(types, args, 48) == count + 1;
}

void objc_install_method(Class target, struct gmethod *m, Class parent, int replace)
{
    s32_display_lift(); /* reads the settings with objects: before the program's methods can run in them */
    const char *name = g2h(m->sel);
    int meta = class_isMetaClass(target);
    int shadow = gclass_for_host_class(target) != NULL;
    if (!strcmp(name, ".cxx_construct") || !strcmp(name, ".cxx_destruct") || !strcmp(name, "forwardInvocation:"))
        return;
    if (meta && (!strcmp(name, "initialize") || !strcmp(name, "load"))) return;
    if (!meta && !strcmp(name, "dealloc")) return;
    SEL sel = sel_host(m->sel);
    const char *types = NULL;
    Method existing = parent ? objc_find_method_quietly(parent, sel) : NULL;
    const char *guest_types = m->types ? (const char *)g2h(m->types) : "v@:";
    if (existing) types = method_getTypeEncoding(existing);
    if (types && !takes_all_arguments(name, guest_types)) {
        char *known = objc_guest_method_types(parent, sel);
        if (known) {
            m->types = gstrdup(known);
            guest_types = g2h(m->types);
            free(known);
        }
    }
    if (types && !types_compatible(types, guest_types)) types = NULL;
    if (!types) types = protocol_types(sel, !meta, guest_types);
    char built[1024];
    if (!types) {
        otype_host_from_guest(guest_types, built, sizeof(built));
        types = built;
    }
    free(m->host_types);
    m->host_types = strdup(types);
    m->plan = NULL;
    int simple = integer_shaped(types);
    IMP imp = simple ? (IMP)shadow_int_imp : forwarding_imp(types);
    if (sel == @selector(countByEnumeratingWithState:objects:count:)) {
        imp = (IMP)shadow_enumerate;
        simple = 1;
    }
    IMP setter = simple ? NULL : setter_imp(sel, types);
    if (setter) {
        imp = setter;
        simple = 1;
    }
    if (m->replaces) {
        /* the system's callers would lose the arguments that follow the named ones */
        struct plan *p = plan_for(target, sel, nil);
        if (p && variadic(p)) return;
        IMP code = imp == (IMP)shadow_enumerate ? NULL : replaced_imp(target, m, sel);
        if (code) {
            imp = code;
            simple = 1;
        }
    }
    if (!shadow) {
        IMP own = own_imp(target, sel);
        if (own && !our_imp(own)) remember_original(target, sel, own);
        SEL forward_sel = @selector(forwardInvocation:);
        IMP forward = own_imp(target, forward_sel);
        if (!simple && forward != (IMP)shadow_forward_invocation) {
            if (forward) remember_original(target, forward_sel, forward);
            class_replaceMethod(target, forward_sel, (IMP)shadow_forward_invocation, "v@:@");
        }
    }
    if (replace) class_replaceMethod(target, sel, imp, types);
    else class_addMethod(target, sel, imp, types);
    flush_own_cache();
    install_window_hooks(target, sel);
    flush_own_cache();
}

static int our_imp(IMP imp)
{
    return imp == (IMP)shadow_int_imp || imp == (IMP)shadow_enumerate || imp == (IMP)shadow_forward_invocation || imp == (IMP)shadow_dealloc ||
           imp == (IMP)shadow_add_observer || imp == (IMP)shadow_remove_observer ||
           imp == (IMP)shadow_set_undefined || imp == (IMP)shadow_get_undefined || imp == (IMP)shadow_initialize ||
           imp == (IMP)shadow_outlet_setter || is_setter_imp(imp) || imp == (IMP)represented_url_imp || imp == forwarding_imp("v") ||
#if defined(__x86_64__)
           imp == (IMP)_objc_msgForward_stret ||
#endif
           0;
}

void objc_adopt_on_host(Class cls, uint32_t list)
{
    for (int depth = 0; list && depth < 16; list = gr32(list), ++depth) {
        uint32_t count = gr32(list + 4);
        for (uint32_t k = 0; k < count; ++k) {
            Protocol *host = objc_protocol_host(gr32(list + 8 + 4 * k));
            if (host) class_addProtocol(cls, host);
        }
    }
}

void objc_shadow_install(struct gclass *rec)
{
    if (rec->shadow || rec->meta) return;
    Class parent = rec->super ? rec->super->shadow : rec->native;
    if (!parent) return;
    char name[512];
    snprintf(name, sizeof(name), "%s", rec->name);
    for (int k = 1; objc_getClass(name); ++k) snprintf(name, sizeof(name), "S32_%s_%d", rec->name, k);
    Class cls = objc_allocateClassPair(parent, name, 0);
    if (!cls) {
        s32_warn("objc: could not create a host class for %s", rec->name);
        return;
    }
    Class meta = object_getClass((id)cls);
    class_addMethod(cls, @selector(forwardInvocation:), (IMP)shadow_forward_invocation, "v@:@");
    class_addMethod(meta, @selector(forwardInvocation:), (IMP)shadow_forward_invocation, "v@:@");
    class_addMethod(cls, @selector(dealloc), (IMP)shadow_dealloc, "v@:");
    class_addMethod(meta, @selector(initialize), (IMP)shadow_initialize, "v@:");
    class_addMethod(cls, @selector(setValue:forUndefinedKey:), (IMP)shadow_set_undefined, "v@:@@");
    class_addMethod(cls, @selector(valueForUndefinedKey:), (IMP)shadow_get_undefined, "@@:@");
    class_addMethod(cls, sel_registerName("_addObserver:forProperty:options:context:"), (IMP)shadow_add_observer, "v@:@@Q^v");
    class_addMethod(cls, sel_registerName("_removeObserver:forProperty:"), (IMP)shadow_remove_observer, "v@:@@");
    for (struct gclass *g = rec; g; g = g->super) objc_adopt_on_host(cls, g->protocols);
    add_outlet_setters(cls, rec, parent);
    objc_register_shadow(rec, cls);
    for (uint32_t k = 0; k < rec->methods.capacity; ++k) {
        if (rec->methods.keys[k]) objc_install_method(cls, (struct gmethod *)(uintptr_t)rec->methods.values[k], parent, 1);
    }
    struct gclass *m = rec->peer;
    for (uint32_t k = 0; k < m->methods.capacity; ++k) {
        if (m->methods.keys[k]) {
            objc_install_method(meta, (struct gmethod *)(uintptr_t)m->methods.values[k], object_getClass((id)parent), 1);
        }
    }
    objc_registerClassPair(cls);
}

static const struct bridge_def objc_msg_bridges[] = {
    BFN("_s32_objc_lookup", b_lookup),
    BFN("_s32_objc_lookup_slow", b_lookup_slow),
    BFN("_s32_objc_lookup_stret", b_lookup_stret),
    BFN("_s32_objc_lookup_super", b_lookup_super),
    BFN("_s32_objc_lookup_super_stret", b_lookup_super_stret),
    BFN("_s32_objc_nesting", b_nesting),
    BFN("_s32_objc_escape", b_escape),
    BFN("__objc_msgForward", b_forward),
    BFN("__objc_msgForward_stret", b_forward_stret),
    BFN("_s32_objc_report_uncaught", b_report_uncaught),
    BFN("_s32_objc_note_caught", b_note_caught),
};

void objc_msg_register(void)
{
    const char *trace = getenv("S32_OBJC_TRACE");
    objc_trace = trace && trace[0] && strcmp(trace, "0") != 0 ? (atoi(trace) > 1 ? 2 : 1) : 0;
    thread_cache_ready = pthread_key_create(&thread_cache_key, thread_cache_free) == 0;
    bridge_register(objc_msg_bridges, sizeof(objc_msg_bridges) / sizeof(objc_msg_bridges[0]));
    forwarders[0] = bridge_lookup("__objc_msgForward");
    forwarders[1] = bridge_lookup("__objc_msgForward_stret");
    super_forwarders[0] = bridge_callback(b_forward_super, "objc forward super");
    super_forwarders[1] = bridge_callback(b_forward_super_stret, "objc forward super stret");
    for (size_t k = 0; k < sizeof(specials) / sizeof(specials[0]); ++k) {
        umap_put(&special_by_sel, (uintptr_t)(void *)sel_registerName(specials[k].name), k + 1);
    }
}
