// sdk: 10.6
/* The mouse steps left the headers with 10.6, IOPSGetProvidingPowerSourceType came with 10.7. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hidsystem/event_status_driver.h>
#include <IOKit/ps/IOPowerSources.h>
#include <stdio.h>
#include <string.h>

extern void NXSetMouseScaling(NXEventHandle handle, NXMouseScaling *scaling);
extern void NXGetMouseScaling(NXEventHandle handle, NXMouseScaling *scaling);
extern CFStringRef IOPSGetProvidingPowerSourceType(CFTypeRef snapshot);

int main(void)
{
    NXEventHandle h = NXOpenEventStatus();
    NXMouseScaling saved, flat, now;
    memset(&saved, 0x55, sizeof(saved));
    memset(&flat, 0, sizeof(flat));
    memset(&now, 0, sizeof(now));
    NXGetMouseScaling(h, &saved);
    printf("size %d, steps %d\n", (int)sizeof(saved), saved.numScaleLevels >= 0 && saved.numScaleLevels <= NX_MAXMOUSESCALINGS);
    flat.numScaleLevels = 1;
    flat.scaleThresholds[0] = 1;
    flat.scaleFactors[0] = 1;
    NXSetMouseScaling(h, &flat);
    NXGetMouseScaling(h, &now);
    printf("flat %d %d %d\n", now.numScaleLevels, now.scaleThresholds[0], now.scaleFactors[0]);
    NXSetMouseScaling(h, &saved);
    NXGetMouseScaling(h, &now);
    printf("put back %d\n", !memcmp(&now, &saved, sizeof(now)));
    NXCloseEventStatus(h);

    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    CFStringRef type = IOPSGetProvidingPowerSourceType(info);
    printf("power from a known source %d\n", type && (CFEqual(type, CFSTR("AC Power")) || CFEqual(type, CFSTR("Battery Power")) || CFEqual(type, CFSTR("UPS Power"))));
    if (info) CFRelease(info);
    return 0;
}
