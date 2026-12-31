#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include "bridge.h"
#include "handles.h"
#include "iokit.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFSerialize.h>
#include <IOKit/IOCFURLAccess.h>
#include <IOKit/IOCFUnserialize.h>
#include <IOKit/IODataQueueClient.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/graphics/IOGraphicsLib.h>
#include <IOKit/kext/KextManager.h>
#include <IOKit/network/IONetworkLib.h>
#include <IOKit/ps/IOPowerSources.h>
#include <mach/mach.h>

void bridge_forward(const char *name, uint32_t *id, struct gcall *c);

enum {
    KEXT_NOT_PRIVILEGED = (int32_t)0xdc008004,
    KEXT_INVALID_ARGUMENT = (int32_t)0xdc008005,
    KEXT_NOT_FOUND = (int32_t)0xdc008006,
};

static const void *object(struct gcall *c, unsigned i) { return A(c, i) ? s32_cf_from_guest(A(c, i)) : NULL; }
static uint32_t guest(const void *host) { return host ? s32_cf_to_guest(host) : 0; }

/* Nothing here has a framebuffer driver a program could talk to, so a connection is never handed out. */
static void refused(struct gcall *c, int32_t error) { R32(c, A(c, 0) ? (uint32_t)error : MACH_SEND_INVALID_DEST); }

BRIDGE(b_IOFramebufferOpen)
{
    if (A(c, 3)) gw32(A(c, 3), 0);
    refused(c, kIOReturnUnsupported);
}

BRIDGE(b_no_connection) { R32(c, MACH_SEND_INVALID_DEST); }
BRIDGE(b_bad_argument) { R32(c, (uint32_t)kIOReturnBadArgument); }
BRIDGE(b_unsupported) { R32(c, (uint32_t)kIOReturnUnsupported); }
BRIDGE(b_nothing) { R32(c, 0); }

/* the count of modes or formats is what a caller looks at first */
BRIDGE(b_no_modes)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOFBGetPixelFormats)
{
    if (A(c, 3)) gw32(A(c, 3), 0);
    R32(c, (uint32_t)kIOReturnBadArgument);
}

BRIDGE(b_IOPSAllocateBlitEngine)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, (uint32_t)kIOReturnUnsupported);
}

BRIDGE(b_IOAccelFindAccelerator)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    refused(c, kIOReturnNoDevice);
}

BRIDGE(b_IODisplayForFramebuffer)
{
    R32(c, A(c, 0) == iokit_display_service(0) ? A(c, 0) : 0);
}

BRIDGE(b_IODisplayCopyParameters)
{
    if (A(c, 2)) gw32(A(c, 2), 0);
    R32(c, (uint32_t)kIOReturnUnsupported);
}

BRIDGE(b_IODisplayMatchDictionaries)
{
    CFDictionaryRef first = object(c, 0), second = object(c, 1);
    R32(c, first && second ? (uint32_t)IODisplayMatchDictionaries(first, second, A(c, 2)) : 0);
}

BRIDGE(b_IOCreateDisplayInfoDictionary)
{
    static uint32_t id;
    bridge_forward("_IODisplayCreateInfoDictionary", &id, c);
}

BRIDGE(b_IOFBGetI2CInterfaceCount)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, KERN_SUCCESS);
}

BRIDGE(b_IOFBCopyI2CInterfaceForBus)
{
    if (A(c, 2)) gw32(A(c, 2), 0);
    R32(c, (uint32_t)kIOReturnNoDevice);
}

BRIDGE(b_IOI2CCopyInterfaceForID)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, (uint32_t)kIOReturnNoDevice);
}

/* a negative number of 32 bits is written with 64 today */
CFDataRef iokit_serialize(CFTypeRef value)
{
    static const char wide[] = "<integer size=\"32\">0xffffffff";
    CFDataRef text = value ? IOCFSerialize(value, 0) : NULL;
    if (!text) return NULL;
    CFMutableDataRef out = CFDataCreateMutableCopy(NULL, 0, text);
    CFRelease(text);
    CFRange found, rest = CFRangeMake(0, CFDataGetLength(out));
    CFDataRef pattern = CFDataCreateWithBytesNoCopy(NULL, (const UInt8 *)wide, sizeof(wide) - 1, kCFAllocatorNull);
    while ((found = CFDataFind(out, pattern, rest, 0)).location != kCFNotFound) {
        CFIndex end = found.location + found.length;
        if (CFDataGetLength(out) > end && CFDataGetBytePtr(out)[end] != '<') {
            CFDataDeleteBytes(out, CFRangeMake(end - 8, 8));
            end -= 8;
        }
        rest = CFRangeMake(end, CFDataGetLength(out) - end);
    }
    CFRelease(pattern);
    return out;
}

BRIDGE(b_IOCFSerialize) { R32(c, A(c, 0) ? guest(iokit_serialize(object(c, 0))) : 0); }

BRIDGE(b_IOCFUnserialize)
{
    CFStringRef error = NULL;
    CFTypeRef value = A(c, 0) ? IOCFUnserialize(AS(c, 0), NULL, A(c, 2), &error) : NULL;
    if (A(c, 3)) gw32(A(c, 3), guest(error));
    else if (error) CFRelease(error);
    R32(c, guest(value));
}

BRIDGE(b_IOURLCreatePropertyFromResource)
{
    SInt32 error = 0;
    CFURLRef url = object(c, 1);
    CFTypeRef value = url ? IOURLCreatePropertyFromResource(NULL, url, object(c, 2), &error) : NULL;
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)error);
    R32(c, guest(value));
}

BRIDGE(b_IOURLCreateDataAndPropertiesFromResource)
{
    SInt32 error = 0;
    CFDataRef data = NULL;
    CFDictionaryRef properties = NULL;
    CFURLRef url = object(c, 1);
    Boolean done = url && IOURLCreateDataAndPropertiesFromResource(NULL, url, A(c, 2) ? &data : NULL, A(c, 3) ? &properties : NULL,
                                                                   object(c, 4), &error);
    if (A(c, 2)) gw32(A(c, 2), guest(data));
    if (A(c, 3)) gw32(A(c, 3), guest(properties));
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)error);
    R32(c, done);
}

BRIDGE(b_IODataQueueDataAvailable) { R32(c, A(c, 0) && IODataQueueDataAvailable(AP(c, 0))); }

BRIDGE(b_IODataQueuePeek)
{
    IODataQueueEntry *entry = A(c, 0) ? IODataQueuePeek(AP(c, 0)) : NULL;
    R32(c, entry ? h2g(entry) : 0);
}

BRIDGE(b_IODataQueueDequeue)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)kIOReturnBadArgument);
        return;
    }
    IOReturn r = IODataQueueDequeue(AP(c, 0), A(c, 1) ? AP(c, 1) : NULL, A(c, 2) ? AP(c, 2) : NULL);
    IODataQueueEntry *entry = r == kIOReturnNoSpace && A(c, 2) ? IODataQueuePeek(AP(c, 0)) : NULL;
    if (entry) gw32(A(c, 2), entry->size);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IODataQueueEnqueue)
{
    R32(c, (uint32_t)(A(c, 0) && (A(c, 1) || !A(c, 2)) ? IODataQueueEnqueue(AP(c, 0), AP(c, 1), A(c, 2)) : kIOReturnBadArgument));
}

BRIDGE(b_IODataQueueWaitForAvailableData)
{
    R32(c, (uint32_t)(A(c, 0) && A(c, 1) ? IODataQueueWaitForAvailableData(AP(c, 0), A(c, 1)) : kIOReturnBadArgument));
}

BRIDGE(b_IODataQueueAllocateNotificationPort) { R32(c, IODataQueueAllocateNotificationPort()); }

BRIDGE(b_IODataQueueSetNotificationPort)
{
    R32(c, (uint32_t)(A(c, 0) ? IODataQueueSetNotificationPort(AP(c, 0), A(c, 1)) : kIOReturnBadArgument));
}

BRIDGE(b_IONetworkOpen)
{
    io_connect_t connect = 0;
    IOReturn r = A(c, 0) && iokit_refuses_devices() ? kIOReturnNotPermitted : IONetworkOpen(A(c, 0), &connect);
    if (A(c, 1)) gw32(A(c, 1), connect);
    R32(c, (uint32_t)r);
}

BRIDGE(b_IONetworkClose) { R32(c, (uint32_t)IONetworkClose(A(c, 0))); }
BRIDGE(b_IONetworkWriteData) { R32(c, (uint32_t)IONetworkWriteData(A(c, 0), A(c, 1), AP(c, 2), A(c, 3))); }
BRIDGE(b_IONetworkReadData) { R32(c, (uint32_t)IONetworkReadData(A(c, 0), A(c, 1), AP(c, 2), AP(c, 3))); }
BRIDGE(b_IONetworkResetData) { R32(c, (uint32_t)IONetworkResetData(A(c, 0), A(c, 1))); }
BRIDGE(b_IONetworkGetDataCapacity) { R32(c, (uint32_t)IONetworkGetDataCapacity(A(c, 0), A(c, 1), AP(c, 2))); }
BRIDGE(b_IONetworkGetDataHandle) { R32(c, (uint32_t)IONetworkGetDataHandle(A(c, 0), AS(c, 1), AP(c, 2))); }

static const char *filter_group(struct gcall *c, io_name_t name)
{
    memset(name, 0, sizeof(io_name_t));
    if (A(c, 1)) strlcpy(name, AS(c, 1), sizeof(io_name_t));
    return name;
}

BRIDGE(b_IONetworkSetPacketFiltersMask)
{
    io_name_t name;
    R32(c, (uint32_t)IONetworkSetPacketFiltersMask(A(c, 0), filter_group(c, name), A(c, 2), A(c, 3)));
}

BRIDGE(b_IONetworkGetPacketFiltersMask)
{
    io_name_t name;
    R32(c, (uint32_t)IONetworkGetPacketFiltersMask(A(c, 0), filter_group(c, name), AP(c, 2), A(c, 3)));
}

BRIDGE(b_IOPSGetBatteryWarningLevel) { R32(c, (uint32_t)IOPSGetBatteryWarningLevel()); }
BRIDGE(b_IOPSCopyExternalPowerAdapterDetails) { R32(c, guest(IOPSCopyExternalPowerAdapterDetails())); }

static void power_changed(void *context)
{
    const struct iokit_target *t = context;
    cpu_call(t->function, &t->context, 1);
}

BRIDGE(b_IOPSNotificationCreateRunLoopSource)
{
    struct iokit_target *t = iokit_target(A(c, 0), A(c, 1));
    R32(c, t ? guest(IOPSNotificationCreateRunLoopSource(power_changed, t)) : 0);
}

BRIDGE(b_IOPSCreateLimitedPowerNotification)
{
    struct iokit_target *t = iokit_target(A(c, 0), A(c, 1));
    R32(c, t ? guest(IOPSCreateLimitedPowerNotification(power_changed, t)) : 0);
}

BRIDGE(b_KextManagerCreateURLForBundleIdentifier)
{
    CFStringRef name = object(c, 1);
    R32(c, name ? guest(KextManagerCreateURLForBundleIdentifier(NULL, name)) : 0);
}

/* only root could load one, and nothing built for these programs would run here */
BRIDGE(b_KextManagerLoadKextWithIdentifier)
{
    CFStringRef name = object(c, 0);
    CFURLRef url = name ? KextManagerCreateURLForBundleIdentifier(NULL, name) : NULL;
    R32(c, (uint32_t)(!name ? KEXT_INVALID_ARGUMENT : url ? KEXT_NOT_PRIVILEGED : KEXT_NOT_FOUND));
    if (url) CFRelease(url);
}

BRIDGE(b_KextManagerLoadKextWithURL) { R32(c, (uint32_t)(A(c, 0) ? KEXT_NOT_PRIVILEGED : KEXT_INVALID_ARGUMENT)); }

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
#define BAD(name) BFN("_" #name, b_bad_argument)
#define GONE(name) BFN("_" #name, b_no_connection)
#define NOT(name) BFN("_" #name, b_unsupported)
    D(IOFramebufferOpen), GONE(IOFBCreateSharedCursor), GONE(IOFBSetBounds), GONE(IOFBSet888To256Table), GONE(IOFBSet256To888Table),
    GONE(IOFBSet444To555Table), GONE(IOFBSet555To444Table), GONE(IOFBSetStartupDisplayModeAndDepth), GONE(IOFBAcknowledgePM),
    BAD(IOFBGetFramebufferInformationForAperture), BAD(IOFBGetFramebufferOffsetForAperture), BAD(IOFBGetCurrentDisplayModeAndDepth),
    BAD(IOFBGetPixelFormat), BAD(IOFBSetCLUT), BAD(IOFBSetGamma), BFN("_IOFBGetDisplayModeCount", b_no_modes), BAD(IOFBGetDisplayModes),
    BAD(IOFBGetDisplayModeInformation), D(IOFBGetPixelFormats), BAD(IOFBGetPixelInformation), BAD(IOFBSetDisplayModeAndDepth),
    BAD(IOFBGetDefaultDisplayMode), BFN("_IOFBGetNotificationMachPort", b_nothing), BAD(IOFBDispatchMessageNotification),
    BAD(IOFBAcknowledgeNotification), BAD(IOFBGetConnectState), BAD(IOFBGetAttributeForFramebuffer), BAD(IOFBSetAttributeForFramebuffer),
    BFN("_IOFBCreateDisplayModeDictionary", b_nothing), BFN("_IOFBGetPixelInfoDictionary", b_nothing), BAD(IOFBSetNewCursor),
    BAD(IOFBSetCursorVisible), BAD(IOFBSetCursorPosition),
    D(IOPSAllocateBlitEngine), NOT(IOPSBlitReset), NOT(IOPSBlitDeallocate), NOT(IOPSBlitIdle), NOT(IOPSBlitFill), NOT(IOPSBlitCopy),
    NOT(IOPSBlitInvert), NOT(IOFBBlitVRAMCopy), NOT(IOFBBlitSurfaceCopy), NOT(IOFBBlitSurfaceSurfaceCopy), NOT(IOFBSynchronize),
    NOT(IOFBBeamPosition), NOT(IOFBMemoryCopy), D(IOAccelFindAccelerator),
    D(IODisplayForFramebuffer), NOT(IODisplayGetFloatParameter), NOT(IODisplaySetFloatParameter), NOT(IODisplaySetIntegerParameter),
    NOT(IODisplayGetIntegerRangeParameter), NOT(IODisplaySetParameters), NOT(IODisplayCommitParameters), D(IODisplayCopyParameters),
    BFN("_IODisplayCopyFloatParameters", b_IODisplayCopyParameters), D(IODisplayMatchDictionaries), D(IOCreateDisplayInfoDictionary),
    D(IOFBGetI2CInterfaceCount), D(IOFBCopyI2CInterfaceForBus), D(IOI2CCopyInterfaceForID), BAD(IOI2CInterfaceOpen), BAD(IOI2CInterfaceClose),
    BAD(IOI2CSendRequest),
    D(IOCFSerialize), D(IOCFUnserialize), D(IOURLCreatePropertyFromResource), D(IOURLCreateDataAndPropertiesFromResource),
    D(IODataQueueDataAvailable), D(IODataQueuePeek), D(IODataQueueDequeue), D(IODataQueueEnqueue), D(IODataQueueWaitForAvailableData),
    D(IODataQueueAllocateNotificationPort), D(IODataQueueSetNotificationPort),
    D(IONetworkOpen), D(IONetworkClose), D(IONetworkWriteData), D(IONetworkReadData), D(IONetworkResetData), D(IONetworkGetDataCapacity),
    D(IONetworkGetDataHandle), D(IONetworkSetPacketFiltersMask), D(IONetworkGetPacketFiltersMask),
    D(IOPSGetBatteryWarningLevel), D(IOPSCopyExternalPowerAdapterDetails), D(IOPSNotificationCreateRunLoopSource), D(IOPSCreateLimitedPowerNotification),
    D(KextManagerCreateURLForBundleIdentifier), D(KextManagerLoadKextWithIdentifier), D(KextManagerLoadKextWithURL),
    BFN("_OSKextLog", b_nothing), BFN("_OSKextVLog", b_nothing),
};

void bridge_iokit_extra_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
