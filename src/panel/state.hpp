#pragma once
#include "core/types.hpp"

namespace checore::panel {

inline bool MbVisualEquals(const SystemSnapshot& a, const SystemSnapshot& b) {
    if (a.isAdmin != b.isAdmin) return false;
    if (a.motherboardRgb.connected != b.motherboardRgb.connected) return false;
    if (a.ramRgb.available != b.ramRgb.available || a.ramRgb.dimms.size() != b.ramRgb.dimms.size()) return false;
    const auto& fa = a.fans;
    const auto& fb = b.fans;
    if (fa.connected != fb.connected || fa.hasTrustedBiosBaseline != fb.hasTrustedBiosBaseline ||
        fa.error != fb.error || fa.cpuTempC != fb.cpuTempC || fa.systemTempC != fb.systemTempC ||
        fa.vrmTempC != fb.vrmTempC || fa.pchTempC != fb.pchTempC || fa.channels.size() != fb.channels.size())
        return false;
    for (size_t i = 0; i < fa.channels.size(); ++i) {
        const auto& ca = fa.channels[i];
        const auto& cb = fb.channels[i];
        if (ca.index != cb.index || ca.name != cb.name || ca.rpm != cb.rpm || ca.isAuto != cb.isAuto ||
            ca.effectivePercent != cb.effectivePercent || ca.isPresent != cb.isPresent ||
            ca.startTempC != cb.startTempC || ca.fullTempC != cb.fullTempC || ca.startPercent != cb.startPercent ||
            ca.hasExtraVectors != cb.hasExtraVectors)
            return false;
    }
    return true;
}

inline bool MouseVisualEquals(const MouseSnapshot& a, const MouseSnapshot& b) {
    if (a.identity != b.identity || a.connected != b.connected || a.isWired != b.isWired ||
        a.hasBattery != b.hasBattery || a.batteryPercent != b.batteryPercent ||
        a.chargingState != b.chargingState || a.hasDpi != b.hasDpi || a.currentDpi != b.currentDpi ||
        a.hasReportRate != b.hasReportRate || a.currentReportRateHz != b.currentReportRateHz ||
        a.hasOnboardProfiles != b.hasOnboardProfiles || a.isOnboardMode != b.isOnboardMode ||
        a.onboardProfileFormat != b.onboardProfileFormat || a.supportedReportRatesHz != b.supportedReportRatesHz ||
        a.hasSlot1Data != b.hasSlot1Data || a.deviceName != b.deviceName || a.protocolVersion != b.protocolVersion)
        return false;
    if (a.hasSlot1Data) {
        if (a.onboardSlot1DefaultIndex != b.onboardSlot1DefaultIndex ||
            a.onboardSlot1ReportRateHz != b.onboardSlot1ReportRateHz)
            return false;
        for (int i = 0; i < 5; ++i) {
            if (a.onboardSlot1Dpis[i] != b.onboardSlot1Dpis[i]) return false;
        }
    }
    return true;
}

inline bool KeyboardVisualEquals(const KeyboardSnapshot& a, const KeyboardSnapshot& b) {
    return a.connected == b.connected && a.receiverPresent == b.receiverPresent && a.asleep == b.asleep &&
           a.isWired == b.isWired && a.isBluetooth == b.isBluetooth && a.identity == b.identity &&
           a.hasBattery == b.hasBattery && a.batteryPercent == b.batteryPercent &&
           a.chargingState == b.chargingState && a.hasLighting == b.hasLighting && a.effectId == b.effectId &&
           a.brightness == b.brightness && a.speed == b.speed && a.colorSlot == b.colorSlot &&
           a.activeColorHex == b.activeColorHex && a.hasSettings == b.hasSettings &&
           a.winKeyLocked == b.winKeyLocked && a.sleepMinutes == b.sleepMinutes &&
           a.knobLightingMode == b.knobLightingMode && a.osMode == b.osMode &&
           a.debounceLevel == b.debounceLevel && a.deviceName == b.deviceName;
}

} // namespace checore::panel
