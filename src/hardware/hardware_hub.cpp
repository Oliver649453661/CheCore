#include "hardware/hardware_hub.hpp"
#include "hardware/platform_info.hpp"
#include <algorithm>
#include <cstdio>

namespace checore {

MouseSnapshot HardwareHub::ReadMouseSnapshot(bool forceRescan) {
    return _mouse.ReadSnapshot(forceRescan);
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
    // USB HID mouse (VID_046D) and motherboard buses (IT5701 + GSA1 ACPI) are independent — probe in parallel!
    struct MouseTask {
        HardwareHub* hub;
        bool force;
        MouseSnapshot out;
    } task{ this, forceRescan, {} };

    auto mouseProc = [](LPVOID p) -> DWORD WINAPI {
        auto* t = static_cast<MouseTask*>(p);
        t->out = t->hub->ReadMouseSnapshot(t->force);
        return 0;
    };

    HANDLE hThread = CreateThread(nullptr, 64 * 1024, mouseProc, &task, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    SystemSnapshot snap = ReadMotherboardSnapshot(forceRescan);
    if (hThread) {
        WaitForSingleObject(hThread, INFINITE);
        CloseHandle(hThread);
        snap.mouse = std::move(task.out);
    } else {
        snap.mouse = ReadMouseSnapshot(forceRescan);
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

LightingApplyResult HardwareHub::ApplyLighting(const LightingRequest& req) {
    LightingApplyResult res;
    bool on = req.lightsEnabled;
    uint8_t mbR = 255, mbG = 255, mbB = 255;
    AppConfig::ParseHexRgb(req.mbColorHex, mbR, mbG, mbB);
    RgbEffectMode mbMode = on ? It5702RgbController::ParseModeName(req.mbMode) : RgbEffectMode::Off;
    int mbBri = on ? req.mbBrightness : 0;

    if (!IsAdministrator()) {
        res.mbOk = _mbRgb.SetAllZones(mbMode, mbR, mbG, mbB, mbBri, req.mbSpeed, req.saveMotherboardFlash,
                                      res.mbFlashSaved, res.mbError);
        return res;
    }

    // Parallelize independent buses: IT5701 USB HID (zero COM) runs concurrently on a 64KB helper thread
    // while the calling thread keeps WMI COM affinity for ENE DDR5 SMBus writes!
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

    HANDLE hMbThread = CreateThread(nullptr, 64 * 1024, mbProc, &mbTask, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);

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
