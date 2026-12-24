#include "hardware/hardware_hub.hpp"
#include "hardware/platform_info.hpp"
#include <algorithm>
#include <cstdio>

namespace checore {

MouseSnapshot HardwareHub::ReadMouseSnapshot(bool forceRescan) {
    return _mouse.ReadSnapshot(forceRescan);
}

KeyboardSnapshot HardwareHub::ReadKeyboardSnapshot(bool forceRescan, bool respectUserIdle) {
    return _keyboard.ReadSnapshot(forceRescan, respectUserIdle);
}

void HardwareHub::SeedKeyboardSnapshot(const KeyboardSnapshot& snap, const std::string& fallbackHex,
                                       int fallbackBrightness, const std::string& fallbackMode) {
    _keyboard.SeedFromSnapshot(snap, fallbackHex, fallbackBrightness, fallbackMode);
}

SystemSnapshot HardwareHub::ReadMotherboardSnapshot(bool forceRescan) {
    SystemSnapshot snap;
    snap.isAdmin = IsAdministrator();

    if (!_hasCachedMb || !_cachedMb.connected || forceRescan) {
        _cachedMb = _mbRgb.Probe();
        _hasCachedMb = true;
    }
    snap.motherboardRgb = _cachedMb;

    snap.fans = _fans.ReadSnapshot(forceRescan);

    if (!_hasCachedRam || !_cachedRam.available || forceRescan) {
        _cachedRam = _ramRgb.Probe(forceRescan);
        _hasCachedRam = true;
    }
    snap.ramRgb = _cachedRam;
    return snap;
}

SystemSnapshot HardwareHub::ReadFullSnapshot(bool forceRescan) {
    // USB HID peripherals (mouse + keyboard) and motherboard buses (IT5701 + GSA1 ACPI) are independent.
    struct PeripheralTask {
        HardwareHub* hub;
        bool force;
        MouseSnapshot mouse;
        KeyboardSnapshot kb;
    } task{ this, forceRescan, {}, {} };

    auto mouseProc = [](LPVOID p) -> DWORD WINAPI {
        auto* t = static_cast<PeripheralTask*>(p);
        t->mouse = t->hub->ReadMouseSnapshot(t->force);
        return 0;
    };
    auto kbProc = [](LPVOID p) -> DWORD WINAPI {
        auto* t = static_cast<PeripheralTask*>(p);
        t->kb = t->hub->ReadKeyboardSnapshot(t->force, false);
        return 0;
    };

    HANDLE hMouse = CreateThread(nullptr, 64 * 1024, mouseProc, &task, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    HANDLE hKb = CreateThread(nullptr, 64 * 1024, kbProc, &task, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    SystemSnapshot snap = ReadMotherboardSnapshot(forceRescan);
    if (hMouse) {
        WaitForSingleObject(hMouse, INFINITE);
        CloseHandle(hMouse);
        snap.mouse = std::move(task.mouse);
    } else {
        snap.mouse = ReadMouseSnapshot(forceRescan);
    }
    if (hKb) {
        WaitForSingleObject(hKb, INFINITE);
        CloseHandle(hKb);
        snap.keyboard = std::move(task.kb);
    } else {
        snap.keyboard = ReadKeyboardSnapshot(forceRescan, false);
    }
    return snap;
}

bool HardwareHub::SetMouseDpi(int dpi, std::string& err) {
    return _mouse.SetDpi(dpi, err);
}

bool HardwareHub::SetMouseReportRateHz(int hz, std::string& err) {
    return _mouse.SetReportRateHz(hz, err);
}

bool HardwareHub::SetMouseOnboardMode(bool onboard, std::string& err) {
    if (!_mouse.SetOnboardMode(onboard, err)) return false;
    if (onboard) {
        std::string ignored;
        _mouse.SetCurrentOnboardSlot(1, ignored);
    }
    return true;
}

bool HardwareHub::WriteMouseOnboardSlot1(const int dpiPresets[5], int defaultIndex, int reportRateHz, std::string& err) {
    if (!_mouse.WriteOnboardSlot1(dpiPresets, defaultIndex, reportRateHz, true, err))
        return false;
    std::string ignored;
    _mouse.SetDpi(dpiPresets[defaultIndex], ignored);
    return true;
}

bool HardwareHub::SetKeyboardSettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, int debounceLevel,
                                      std::string& err) {
    return _keyboard.ApplySettings(sleepMinutes, knobLightingMode, winKeyLocked, debounceLevel, err);
}

bool HardwareHub::PreviewKeyboardLighting(bool enabled, uint8_t r, uint8_t g, uint8_t b, int brightnessPercent,
                                          ByKeyboardClient::CancelToken cancel) {
    return _keyboard.PreviewLighting(enabled, r, g, b, brightnessPercent, cancel);
}

bool HardwareHub::KeepAliveKeyboardRam() {
    return _keyboard.KeepAliveRam();
}

LightingApplyResult HardwareHub::ApplyLighting(const LightingRequest& req, ByKeyboardClient::CancelToken kbCancel) {
    LightingApplyResult res;
    const bool on = req.lightsEnabled;
    const bool kbOn = on && req.kbEnabled;
    const std::string kbMode = kbOn ? (req.syncKbWithMotherboard ? req.mbMode : req.kbMode) : "Off";
    uint8_t kbR = 255, kbG = 255, kbB = 255;
    AppConfig::ParseHexRgb(req.syncKbWithMotherboard ? req.mbColorHex : req.kbColorHex, kbR, kbG, kbB);
    const int kbBri = kbOn ? (req.syncKbWithMotherboard ? req.mbBrightness : req.kbBrightness) : 0;
    const int kbSpd = req.syncKbWithMotherboard
                          ? std::clamp(1 + (std::clamp(req.mbSpeed, 1, 6) - 1) * 4 / 5, 1, 5)
                          : std::clamp(req.kbSpeed, 1, 5);

    // Pure keyboard update: skip IT5701 and SMBus completely.
    if (!req.touchMb && !req.touchRam && req.touchKb) {
        res.kbAttempted = true;
        res.kbOk = _keyboard.ApplyLighting(kbOn, kbMode, kbR, kbG, kbB, kbBri, kbSpd, res.kbError, kbCancel);
        return res;
    }

    const bool wantMb = req.touchMb;
    const bool wantRam = req.touchRam && IsAdministrator();
    const bool wantKb = req.touchKb;

    struct KbLightTask {
        ByKeyboardClient* ctrl;
        bool enabled;
        std::string mode;
        uint8_t r, g, b;
        int bri, spd;
        ByKeyboardClient::CancelToken cancel;
        bool attempted = false;
        bool ok = false;
        std::string err;
    } kbTask{ &_keyboard, kbOn, kbMode, kbR, kbG, kbB, kbBri, kbSpd, kbCancel, false, false, {} };

    auto kbProc = [](LPVOID p) -> DWORD WINAPI {
        auto* t = static_cast<KbLightTask*>(p);
        std::string err;
        t->ok = t->ctrl->ApplyLighting(t->enabled, t->mode, t->r, t->g, t->b, t->bri, t->spd, err, t->cancel);
        if (t->ok || err != "键盘未连接") {
            t->attempted = true;
            t->err = std::move(err);
        }
        return 0;
    };

    HANDLE hKbThread = wantKb
                           ? CreateThread(nullptr, 64 * 1024, kbProc, &kbTask, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)
                           : nullptr;

    uint8_t mbR = 255, mbG = 255, mbB = 255;
    AppConfig::ParseHexRgb(req.mbColorHex, mbR, mbG, mbB);
    RgbEffectMode mbMode = on ? It5702RgbController::ParseModeName(req.mbMode) : RgbEffectMode::Off;
    int mbBri = on ? req.mbBrightness : 0;

    if (wantMb && !wantRam) {
        res.mbAttempted = true;
        res.mbOk = _mbRgb.SetAllZones(mbMode, mbR, mbG, mbB, mbBri, req.mbSpeed, req.saveMotherboardFlash,
                                      res.mbFlashSaved, res.mbError);
    } else if (wantRam) {
        // Parallelize independent buses: IT5701 USB HID (zero COM) runs concurrently on a 64KB helper thread
        // while the calling thread keeps WMI COM affinity for ENE DDR5 SMBus writes.
        struct MbLightTask {
            It5702RgbController* ctrl;
            RgbEffectMode mode;
            uint8_t r, g, b;
            int bri, spd;
            bool saveFlash;
            bool ok = false;
            bool flashSaved = false;
            std::string err;
        } mbTask{ &_mbRgb, mbMode, mbR, mbG, mbB, mbBri, req.mbSpeed, req.saveMotherboardFlash, false, false, {} };

        auto mbProc = [](LPVOID p) -> DWORD WINAPI {
            auto* t = static_cast<MbLightTask*>(p);
            t->ok = t->ctrl->SetAllZones(t->mode, t->r, t->g, t->b, t->bri, t->spd, t->saveFlash, t->flashSaved, t->err);
            return 0;
        };

        HANDLE hMbThread = wantMb
                               ? CreateThread(nullptr, 64 * 1024, mbProc, &mbTask, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)
                               : nullptr;

        res.ramAttempted = true;
        bool ramOn = on && req.ramEnabled;
        std::string ramMode = ramOn
            ? (req.syncRamWithMotherboard ? It5702RgbController::MapMbModeToRamMode(req.mbMode) : req.ramMode)
            : "Off";
        uint8_t rR = 255, rG = 255, rB = 255;
        AppConfig::ParseHexRgb(req.syncRamWithMotherboard ? req.mbColorHex : req.ramColorHex, rR, rG, rB);
        int ramBri = ramOn ? (req.syncRamWithMotherboard ? req.mbBrightness : req.ramBrightness) : 0;
        int ramSpd = req.syncRamWithMotherboard ? std::max(1, std::min(5, req.mbSpeed)) : req.ramSpeed;

        res.ramOk = _ramRgb.ApplyAllDimms(ramMode, rR, rG, rB, ramBri, ramSpd, res.ramError);

        if (wantMb) {
            res.mbAttempted = true;
            if (hMbThread) {
                WaitForSingleObject(hMbThread, INFINITE);
                CloseHandle(hMbThread);
                res.mbOk = mbTask.ok;
                res.mbFlashSaved = mbTask.flashSaved;
                res.mbError = std::move(mbTask.err);
            } else {
                res.mbOk = _mbRgb.SetAllZones(mbMode, mbR, mbG, mbB, mbBri, req.mbSpeed, req.saveMotherboardFlash,
                                              res.mbFlashSaved, res.mbError);
            }
        }
    }

    if (hKbThread) {
        WaitForSingleObject(hKbThread, INFINITE);
        CloseHandle(hKbThread);
        res.kbAttempted = kbTask.attempted;
        res.kbOk = kbTask.ok;
        res.kbError = std::move(kbTask.err);
    }
    return res;
}

bool HardwareHub::ApplyFanProfile(const std::string& profileName, const FanChannelConfig customChannels[6], std::string& err) {
    return _fans.ApplyProfile(profileName, customChannels, err);
}

bool HardwareHub::SetSingleFanManual(int channelIndex, int percent, std::string& err) {
    return _fans.SetSingleChannelManual(channelIndex, percent, err);
}

bool HardwareHub::SetSingleFanCurve(int channelIndex, int startTempC, int fullTempC, int startPercent, std::string& err) {
    return _fans.SetSingleChannelCurve(channelIndex, startTempC, fullTempC, startPercent, err);
}

void HardwareHub::RestoreSafeOnExit() {
    _fans.RestoreSafeOnExit();
}

JsonValue HardwareHub::RunFullProbeJson() {
    SystemSnapshot s = ReadFullSnapshot(true);
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    char ts[32];
    std::snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour,
                  st.wMinute, st.wSecond);

    auto hex16 = [](uint16_t v) {
        char b[12];
        std::snprintf(b, sizeof(b), "0x%04X", v);
        return std::string(b);
    };
    auto hex8 = [](uint8_t v) {
        char b[12];
        std::snprintf(b, sizeof(b), "0x%02X", v);
        return std::string(b);
    };

    JsonValue root = JsonValue::MakeObject();
    root.Set("timestamp", JsonValue::MakeString(ts));
    root.Set("isAdmin", JsonValue::MakeBool(s.isAdmin));
    const auto hardware = PlatformInfo::Detect();
    JsonValue platform = JsonValue::MakeObject();
    if (hardware.aorusIce) platform.Set("board", JsonValue::MakeString("B650M AORUS ELITE AX ICE"));
    if (!hardware.cpuLabel.empty()) platform.Set("processor", JsonValue::MakeString(hardware.cpuLabel));
    if (hardware.asgardDdr5) platform.Set("memory", JsonValue::MakeString("Asgard DDR5"));
    if (hardware.dimmCount) platform.Set("installedDimms", JsonValue::MakeInt(hardware.dimmCount));
    if (hardware.moduleGiB) platform.Set("moduleGiB", JsonValue::MakeInt(hardware.moduleGiB));
    root.Set("platform", std::move(platform));

    JsonValue mouse = JsonValue::MakeObject();
    mouse.Set("connected", JsonValue::MakeBool(s.mouse.connected));
    mouse.Set("deviceName", JsonValue::MakeString(s.mouse.deviceName));
    mouse.Set("productId", JsonValue::MakeString(hex16(s.mouse.productId)));
    if (s.mouse.identity.family == MouseFamily::ProXSuperlight && s.mouse.identity.extension != 0xff)
        mouse.Set("extendedModelId", JsonValue::MakeInt(s.mouse.identity.extension));
    const auto finish = s.mouse.identity.Finish();
    if (finish != ShellFinish::Unknown) {
        constexpr const char* names[] = {"", "black", "white", "magenta", "red"};
        mouse.Set("shellColor", JsonValue::MakeString(names[static_cast<unsigned>(finish)]));
    }
    mouse.Set("isWired", JsonValue::MakeBool(s.mouse.isWired));
    mouse.Set("protocolVersion", s.mouse.protocolVersion.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(s.mouse.protocolVersion));
    mouse.Set("batteryPercent", s.mouse.hasBattery ? JsonValue::MakeInt(s.mouse.batteryPercent) : JsonValue::MakeNull());
    mouse.Set("currentDpi", s.mouse.hasDpi ? JsonValue::MakeInt(s.mouse.currentDpi) : JsonValue::MakeNull());
    mouse.Set("reportRateHz", s.mouse.hasReportRate ? JsonValue::MakeInt(s.mouse.currentReportRateHz) : JsonValue::MakeNull());
    mouse.Set("isOnboardMode", s.mouse.hasOnboardProfiles ? JsonValue::MakeBool(s.mouse.isOnboardMode) : JsonValue::MakeNull());
    mouse.Set("error", s.mouse.lastError.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(s.mouse.lastError));
    root.Set("mouse", std::move(mouse));

    JsonValue kb = JsonValue::MakeObject();
    kb.Set("connected", JsonValue::MakeBool(s.keyboard.connected));
    kb.Set("receiverPresent", JsonValue::MakeBool(s.keyboard.receiverPresent));
    kb.Set("asleep", JsonValue::MakeBool(s.keyboard.asleep));
    kb.Set("deviceName", JsonValue::MakeString(s.keyboard.deviceName));
    kb.Set("vendorId", JsonValue::MakeString(hex16(s.keyboard.vendorId)));
    kb.Set("productId", JsonValue::MakeString(hex16(s.keyboard.productId)));
    if (s.keyboard.identity.family == KeyboardFamily::IlovbeeB87) {
        kb.Set("family", JsonValue::MakeString("ilovbee-b87"));
        kb.Set("finish", JsonValue::MakeString("bee-forest"));
    }
    if (!s.keyboard.identity.firmwareVersion.empty())
        kb.Set("firmwareVersion", JsonValue::MakeString(s.keyboard.identity.firmwareVersion));
    kb.Set("isWired", JsonValue::MakeBool(s.keyboard.isWired));
    kb.Set("isBluetooth", JsonValue::MakeBool(s.keyboard.isBluetooth));
    kb.Set("batteryPercent", s.keyboard.hasBattery ? JsonValue::MakeInt(s.keyboard.batteryPercent) : JsonValue::MakeNull());
    if (s.keyboard.hasLighting) {
        kb.Set("effectId", JsonValue::MakeInt(s.keyboard.effectId));
        kb.Set("effectMode", JsonValue::MakeString(ByKeyboardClient::EffectIdToModeName(s.keyboard.effectId)));
        kb.Set("brightness", JsonValue::MakeInt(ByKeyboardClient::HwBrightnessToPercent(s.keyboard.brightness)));
        kb.Set("speed", JsonValue::MakeInt(s.keyboard.speed + 1));
        kb.Set("colorSlot", JsonValue::MakeInt(s.keyboard.colorSlot));
        kb.Set("colorHex", JsonValue::MakeString(s.keyboard.activeColorHex));
    }
    if (s.keyboard.hasSettings) {
        kb.Set("sleepMinutes", JsonValue::MakeInt(s.keyboard.sleepMinutes));
        kb.Set("knobLightingMode", JsonValue::MakeBool(s.keyboard.knobLightingMode));
        kb.Set("winKeyLocked", JsonValue::MakeBool(s.keyboard.winKeyLocked));
        kb.Set("debounceLevel", JsonValue::MakeInt(s.keyboard.debounceLevel));
    }
    kb.Set("error", s.keyboard.lastError.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(s.keyboard.lastError));
    root.Set("keyboard", std::move(kb));

    JsonValue mb = JsonValue::MakeObject();
    mb.Set("connected", JsonValue::MakeBool(s.motherboardRgb.connected));
    mb.Set("productString", JsonValue::MakeString(s.motherboardRgb.productString));
    mb.Set("firmwareVersion", JsonValue::MakeString(s.motherboardRgb.firmwareVersion));
    mb.Set("chipId", JsonValue::MakeString(s.motherboardRgb.chipIdHex));
    mb.Set("productId", JsonValue::MakeString(hex16(s.motherboardRgb.productId)));
    mb.Set("stripDetectMask", JsonValue::MakeString(hex8(s.motherboardRgb.stripDetectMask)));
    mb.Set("error", s.motherboardRgb.error.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(s.motherboardRgb.error));
    root.Set("motherboardRgb", std::move(mb));

    JsonValue fans = JsonValue::MakeObject();
    fans.Set("connected", JsonValue::MakeBool(s.fans.connected));
    fans.Set("hasTrustedBiosBaseline", JsonValue::MakeBool(s.fans.hasTrustedBiosBaseline));
    fans.Set("chipName", JsonValue::MakeString(s.fans.chipName));
    fans.Set("ecPorts", JsonValue::MakeString(s.fans.ecPorts));
    fans.Set("cpuTempC", JsonValue::MakeInt(s.fans.cpuTempC));
    fans.Set("systemTempC", JsonValue::MakeInt(s.fans.systemTempC));
    fans.Set("vrmTempC", JsonValue::MakeInt(s.fans.vrmTempC));
    fans.Set("pchTempC", JsonValue::MakeInt(s.fans.pchTempC));
    JsonValue fchs = JsonValue::MakeArray();
    for (const auto& c : s.fans.channels) {
        JsonValue co = JsonValue::MakeObject();
        co.Set("index", JsonValue::MakeInt(c.index));
        co.Set("name", JsonValue::MakeString(c.name));
        co.Set("rpm", JsonValue::MakeInt(c.rpm));
        co.Set("isAuto", JsonValue::MakeBool(c.isAuto));
        co.Set("hasExtraVectors", JsonValue::MakeBool(c.hasExtraVectors));
        co.Set("effectivePercent", JsonValue::MakeInt(c.effectivePercent));
        co.Set("isPresent", JsonValue::MakeBool(c.isPresent));
        fchs.Push(std::move(co));
    }
    fans.Set("channels", std::move(fchs));
    fans.Set("error", s.fans.error.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(s.fans.error));
    root.Set("fans", std::move(fans));

    JsonValue ram = JsonValue::MakeObject();
    ram.Set("available", JsonValue::MakeBool(s.ramRgb.available));
    ram.Set("summary", JsonValue::MakeString(s.ramRgb.summary));
    JsonValue darr = JsonValue::MakeArray();
    for (const auto& d : s.ramRgb.dimms) {
        JsonValue dj = JsonValue::MakeObject();
        dj.Set("transport", JsonValue::MakeString(d.transport));
        dj.Set("addr7", JsonValue::MakeString(hex8(d.addr7)));
        dj.Set("chipName", JsonValue::MakeString(d.chipName));
        dj.Set("ledCount", JsonValue::MakeInt(d.ledCount));
        darr.Push(std::move(dj));
    }
    ram.Set("dimms", std::move(darr));
    ram.Set("error", s.ramRgb.error.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(s.ramRgb.error));
    root.Set("ramRgb", std::move(ram));

    return root;
}

} // namespace checore
