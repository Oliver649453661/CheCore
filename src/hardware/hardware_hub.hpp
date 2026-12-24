#pragma once

#include "hardware/acpi_wmi.hpp"
#include "hardware/by_keyboard.hpp"
#include "hardware/fan_controller.hpp"
#include "hardware/hidpp_mouse.hpp"
#include "hardware/it5702_rgb.hpp"
#include "hardware/ram_rgb.hpp"
#include "core/types.hpp"
#include "core/util.hpp"
#include <string>

namespace checore {

class HardwareHub {
public:
    HardwareHub() : _fans(_wmi), _ramRgb(_wmi) {}

    HidppClient& Mouse() { return _mouse; }
    ByKeyboardClient& Keyboard() { return _keyboard; }
    AcpiWmiBridge& Wmi() { return _wmi; }
    It5702RgbController& MotherboardRgb() { return _mbRgb; }
    SuperIoFanController& Fans() { return _fans; }
    RamRgbController& RamRgb() { return _ramRgb; }

    MouseSnapshot ReadMouseSnapshot(bool forceRescan = false);
    KeyboardSnapshot ReadKeyboardSnapshot(bool forceRescan = false, bool respectUserIdle = false);
    void SeedKeyboardSnapshot(const KeyboardSnapshot& snap, const std::string& fallbackHex = {},
                              int fallbackBrightness = 0, const std::string& fallbackMode = {});
    bool GetLastKeyboardSnapshot(KeyboardSnapshot& out) const { return _keyboard.LastKnownSnapshot(out); }
    SystemSnapshot ReadMotherboardSnapshot(bool forceRescan = false);
    SystemSnapshot ReadFullSnapshot(bool forceRescan = false);

    bool SetMouseDpi(int dpi, std::string& err);
    bool SetMouseReportRateHz(int hz, std::string& err);
    bool SetMouseOnboardMode(bool onboard, std::string& err);
    bool WriteMouseOnboardSlot1(const int dpiPresets[5], int defaultIndex, int reportRateHz, std::string& err);

    bool SetKeyboardSettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, int debounceLevel,
                             std::string& err);
    bool PreviewKeyboardLighting(bool enabled, uint8_t r, uint8_t g, uint8_t b, int brightnessPercent,
                                 ByKeyboardClient::CancelToken cancel = {});
    bool KeepAliveKeyboardRam();
    LightingApplyResult ApplyLighting(const LightingRequest& req, ByKeyboardClient::CancelToken kbCancel = {});
    bool ApplyFanProfile(const std::string& profileName, const FanChannelConfig customChannels[6], std::string& err);
    bool SetSingleFanManual(int channelIndex, int percent, std::string& err);
    bool SetSingleFanCurve(int channelIndex, int startTempC, int fullTempC, int startPercent, std::string& err);
    void RestoreSafeOnExit();
    void ShutdownWmi() { _wmi.ShutdownOnCurrentThread(); }

    JsonValue RunFullProbeJson();

private:
    HidppClient _mouse;
    ByKeyboardClient _keyboard;
    AcpiWmiBridge _wmi;
    It5702RgbController _mbRgb;
    SuperIoFanController _fans;
    RamRgbController _ramRgb;

    bool _hasCachedMb = false;
    It5702Info _cachedMb;
    bool _hasCachedRam = false;
    RamRgbSnapshot _cachedRam;
};

} // namespace checore
