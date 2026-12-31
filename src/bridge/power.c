#include "bridge.h"
#include "handles.h"

#include <IOKit/ps/IOPowerSources.h>

enum { unimpErr = -4 };

BRIDGE(b_Unimplemented) { R32(c, (uint32_t)unimpErr); }
BRIDGE(b_Nothing) { (void)c; }
BRIDGE(b_Zero) { R32(c, 0); }
BRIDGE(b_True) { R32(c, 1); }

BRIDGE(b_IdleUpdate) { R32(c, (uint32_t)-1); }

BRIDGE(b_GetScaledBatteryInfo)
{
    if (A(c, 1)) memset(g2h(A(c, 1)), 0, 4);
}

BRIDGE(b_GetBatteryTimes)
{
    if (A(c, 1)) memset(g2h(A(c, 1)), 0, 16);
}

BRIDGE(b_GetWakeupTimer)
{
    if (!A(c, 0)) return;
    gw32(A(c, 0), 0);
    gw8(A(c, 0) + 4, 0);
}

static const struct bridge_def defs[] = {
    BFN("_BatteryStatus", b_Unimplemented),
    BFN("_DelaySystemIdle", b_Unimplemented),
    BFN("_DisableWUTime", b_Unimplemented),
    BFN("_GetLastActivity", b_Unimplemented),
    BFN("_GetSoundMixerState", b_Unimplemented),
    BFN("_GetStartupTimer", b_Unimplemented),
    BFN("_GetWUTime", b_Unimplemented),
    BFN("_HardDiskQInstall", b_Unimplemented),
    BFN("_HardDiskQRemove", b_Unimplemented),
    BFN("_ModemStatus", b_Unimplemented),
    BFN("_PMgrStateQInstall", b_Unimplemented),
    BFN("_PMgrStateQRemove", b_Unimplemented),
    BFN("_SetSoundMixerState", b_Unimplemented),
    BFN("_SetStartupTimer", b_Unimplemented),
    BFN("_SetWUTime", b_Unimplemented),
    BFN("_AOff", b_Nothing),
    BFN("_AOn", b_Nothing),
    BFN("_AOnIgnoreModem", b_Nothing),
    BFN("_BOff", b_Nothing),
    BFN("_BOn", b_Nothing),
    BFN("_AutoSleepControl", b_Nothing),
    BFN("_DimmingControl", b_Nothing),
    BFN("_DisableIdle", b_Nothing),
    BFN("_EnableIdle", b_Nothing),
    BFN("_EnableProcessorCycling", b_Nothing),
    BFN("_SetDimSuspendState", b_Nothing),
    BFN("_SetDimmingTimeout", b_Nothing),
    BFN("_SetHardDiskTimeout", b_Nothing),
    BFN("_SetSleepTimeout", b_Nothing),
    BFN("_SetIntModemState", b_Nothing),
    BFN("_SetSCSIDiskModeAddress", b_Nothing),
    BFN("_SetSpindownDisable", b_Nothing),
    BFN("_SetWakeupTimer", b_Nothing),
    BFN("_SpinDownHardDisk", b_Nothing),
    BFN("_GetSleepTimeout", b_Zero),
    BFN("_GetHardDiskTimeout", b_Zero),
    BFN("_GetDimmingTimeout", b_Zero),
    BFN("_IsAutoSlpControlDisabled", b_Zero),
    BFN("_IsDimmingControlDisabled", b_Zero),
    BFN("_IsSpindownDisabled", b_Zero),
    BFN("_GetDimSuspendState", b_Zero),
    BFN("_IsProcessorCyclingEnabled", b_Zero),
    BFN("_FullProcessorSpeed", b_True),
    BFN("_SetProcessorSpeed", b_Zero),
    BFN("_HardDiskPowered", b_Zero),
    BFN("_GetSCSIDiskModeAddress", b_Zero),
    BFN("_GetIntModemInfo", b_Zero),
    BFN("_PMFeatures", b_Zero),
    BFN("_PMSelectorCount", b_Zero),
    BFN("_GetBatteryVoltage", b_Zero),
    BFN("_GetScaledBatteryInfo", b_GetScaledBatteryInfo),
    BFN("_GetBatteryTimes", b_GetBatteryTimes),
    BFN("_GetWakeupTimer", b_GetWakeupTimer),
    BFN("_IdleUpdate", b_IdleUpdate),
    BFN("_NewHDSpindownUPP", bridge_upp_new),
    BFN("_NewPMgrStateChangeUPP", bridge_upp_new),
    BFN("_DisposeHDSpindownUPP", bridge_upp_dispose),
    BFN("_DisposePMgrStateChangeUPP", bridge_upp_dispose),
    BFN("_InvokeHDSpindownUPP", bridge_upp_invoke1),
    BFN("_InvokePMgrStateChangeUPP", bridge_upp_invoke2),
};

BRIDGE(b_IOPSCopyPowerSourcesInfo) { R32(c, s32_cf_to_guest(IOPSCopyPowerSourcesInfo())); }
BRIDGE(b_IOPSCopyPowerSourcesList) { R32(c, s32_cf_to_guest(IOPSCopyPowerSourcesList((CFTypeRef)s32_cf_from_guest(A(c, 0))))); }
BRIDGE(b_IOPSGetPowerSourceDescription)
{
    CFTypeRef blob = s32_cf_from_guest(A(c, 0)), source = s32_cf_from_guest(A(c, 1));
    R32(c, blob && source ? s32_cf_to_guest(IOPSGetPowerSourceDescription(blob, source)) : 0);
}

BRIDGE(b_IOPSGetProvidingPowerSourceType)
{
    CFTypeRef blob = s32_cf_from_guest(A(c, 0));
    CFStringRef type = blob ? IOPSGetProvidingPowerSourceType(blob) : NULL;
    R32(c, type ? s32_cf_to_guest(type) : 0);
}

static const struct bridge_def ps_defs[] = {
    BFN("_IOPSGetProvidingPowerSourceType", b_IOPSGetProvidingPowerSourceType),
    BFN("_IOPSCopyPowerSourcesInfo", b_IOPSCopyPowerSourcesInfo),
    BFN("_IOPSCopyPowerSourcesList", b_IOPSCopyPowerSourcesList),
    BFN("_IOPSGetPowerSourceDescription", b_IOPSGetPowerSourceDescription),
};

void bridge_power_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    bridge_register(ps_defs, sizeof(ps_defs) / sizeof(ps_defs[0]));
}
