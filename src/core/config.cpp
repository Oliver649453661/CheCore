#include "core/util.hpp"
#include <algorithm>
#include <cstdio>

namespace checore {

// ---- AppConfig ----

static bool IsCriticalChannel(int i) { return i == 0 || i == 4 || i == 5; }
static int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

AppConfig::AppConfig() {
    const char* names[6] = { "CPU", "System 1", "System 2", "System 3", "CPU OPT", "Pump" };
    const int manP[6]   = { 50, 40, 40, 40, 60, 65 };
    const int startT[6] = { 50, 34, 34, 34, 50, 40 };
    const int fullT[6]  = { 80, 55, 55, 55, 80, 74 };
    const int startP[6] = { 32, 32, 32, 32, 30, 65 };
    for (int i = 0; i < 6; i++) {
        customChannels[i].index = i;
        customChannels[i].name = names[i];
        customChannels[i].overrideEnabled = false;
        customChannels[i].customManual = false;
        customChannels[i].manualPercent = manP[i];
        customChannels[i].startTempC = startT[i];
        customChannels[i].fullTempC = fullT[i];
        customChannels[i].startPercent = startP[i];
    }
}

bool AppConfig::TryParseFanProfile(const std::string& input, std::string& canonical) {
    std::string lo = ToLowerAscii(TrimAscii(input));
    if (lo == "bios") { canonical = "Bios"; return true; }
    if (lo == "silent") { canonical = "Silent"; return true; }
    if (lo == "standard") { canonical = "Standard"; return true; }
    if (lo == "turbo") { canonical = "Turbo"; return true; }
    if (lo == "full") { canonical = "Full"; return true; }
    if (lo == "custom") { canonical = "Custom"; return true; }
    return false;
}

std::string AppConfig::NormalizeHex(const std::string& hex, const std::string& fallback) {
    std::string s = TrimAscii(hex);
    if (s.empty()) return fallback;
    if (s[0] != '#') s = "#" + s;
    if (s.size() != 7) return fallback;
    for (size_t i = 1; i < 7; i++) {
        char c = s[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!ok) return fallback;
        if (c >= 'a' && c <= 'f') s[i] = (char)(c - 'a' + 'A');
    }
    return s;
}

void AppConfig::ParseHexRgb(const std::string& hex, uint8_t& r, uint8_t& g, uint8_t& b) {
    std::string s = NormalizeHex(hex, "#FFFFFF");
    auto hexByte = [&](size_t off) -> uint8_t {
        auto hd = [](char c) -> uint8_t {
            if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
            if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
            return 0;
        };
        return (uint8_t)((hd(s[off]) << 4) | hd(s[off + 1]));
    };
    r = hexByte(1);
    g = hexByte(3);
    b = hexByte(5);
}

void AppConfig::SetLightsEnabled(bool enabled, int restoreBrightness) {
    lightsEnabled = enabled;
    if (!enabled) return;
    if (mbBrightness == 0) mbBrightness = std::clamp(restoreBrightness, 5, 100);
    if (_stricmp(mbMode.c_str(), "off") == 0) mbMode = "Static";
}

void AppConfig::Normalize() {
    theme = ToLowerAscii(TrimAscii(theme));
    if (theme != "auto" && theme != "light" && theme != "dark") theme = "auto";
    pollIntervalSeconds = ClampInt(pollIntervalSeconds, 2, 30);
    mousePollIntervalSeconds = ClampInt(mousePollIntervalSeconds, 15, 600);

    for (int i = 0; i < 5; i++) {
        int d = ClampInt(dpiPresets[i], 100, 25600);
        dpiPresets[i] = ((d + 25) / 50) * 50;
    }
    defaultDpiIndex = ClampInt(defaultDpiIndex, 0, 4);
    if (preferredReportRateHz != 125 && preferredReportRateHz != 250 && preferredReportRateHz != 500 && preferredReportRateHz != 1000)
        preferredReportRateHz = 1000;
    lowBatteryThreshold = ClampInt(lowBatteryThreshold, 5, 50);

    if (mbMode.empty()) mbMode = "Static";
    mbColorHex = NormalizeHex(mbColorHex, "#DCEEFF");
    mbBrightness = ClampInt(mbBrightness, 0, 100);
    mbSpeed = ClampInt(mbSpeed, 1, 6);

    if (ramMode.empty()) ramMode = "Static";
    ramColorHex = NormalizeHex(ramColorHex, "#FFFFFF");
    ramBrightness = ClampInt(ramBrightness, 0, 100);
    ramSpeed = ClampInt(ramSpeed, 1, 5);

    if (kbMode.empty()) kbMode = "Static";
    kbColorHex = NormalizeHex(kbColorHex, "#DCEEFF");
    kbBrightness = ClampInt(kbBrightness, 0, 100);
    kbSpeed = ClampInt(kbSpeed, 1, 5);

    std::string canonical;
    fanProfile = TryParseFanProfile(fanProfile, canonical) ? canonical : "Bios";

    const char* defaultNames[6] = { "CPU", "System 1", "System 2", "System 3", "CPU OPT", "Pump" };
    for (int i = 0; i < 6; i++) {
        auto& ch = customChannels[i];
        ch.index = i;
        if (ch.name.empty()) ch.name = defaultNames[i];
        bool crit = IsCriticalChannel(i);
        if (crit) ch.customManual = false;
        ch.manualPercent = ClampInt(ch.manualPercent, 25, 100);
        ch.startTempC = ClampInt(ch.startTempC, 15, 60);
        int maxFull = crit ? 80 : 85;
        ch.fullTempC = ClampInt(ch.fullTempC, ch.startTempC + 10, maxFull);
        ch.startPercent = ClampInt(ch.startPercent, 25, 100);
    }
}

bool AppConfig::ResolveIsDarkTheme() const {
    if (theme == "dark") return true;
    if (theme == "light") return false;
    return !IsWindowsLightTheme(L"AppsUseLightTheme");
}

AppConfig AppConfig::Load() {
    AppConfig cfg;
    UniqueHandle mtx(CreateMutexW(nullptr, FALSE, L"Local\\CheCore_Config_Mutex"));
    DWORD wr = mtx.Valid() ? WaitForSingleObject(mtx.Get(), 2000) : WAIT_FAILED;
    bool owned = (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED);

    std::wstring path = GetConfigPath();
    std::string raw;
    bool loaded = false;
    const bool exists = FileExistsW(path);
    if (exists && ReadFileUtf8(path, raw)) {
        JsonValue root;
        if (ParseJson(raw, root) && root.type == JsonValue::Type::Object) {
            if (auto* v = root.Find("Theme")) cfg.theme = v->AsString(cfg.theme);
            if (auto* v = root.Find("PollIntervalSeconds")) cfg.pollIntervalSeconds = v->AsInt(cfg.pollIntervalSeconds);
            if (auto* v = root.Find("MousePollIntervalSeconds")) cfg.mousePollIntervalSeconds = v->AsInt(cfg.mousePollIntervalSeconds);
            if (auto* v = root.Find("ApplyOnStartup")) cfg.applyOnStartup = v->AsBool(cfg.applyOnStartup);

            if (auto* v = root.Find("DpiPresets"); v && v->type == JsonValue::Type::Array && v->arr.size() == 5) {
                for (int i = 0; i < 5; i++) cfg.dpiPresets[i] = v->arr[i].AsInt(cfg.dpiPresets[i]);
            }
            if (auto* v = root.Find("DefaultDpiIndex")) cfg.defaultDpiIndex = v->AsInt(cfg.defaultDpiIndex);
            if (auto* v = root.Find("PreferredReportRateHz")) cfg.preferredReportRateHz = v->AsInt(cfg.preferredReportRateHz);
            if (auto* v = root.Find("LowBatteryThreshold")) cfg.lowBatteryThreshold = v->AsInt(cfg.lowBatteryThreshold);

            if (auto* v = root.Find("LightsEnabled")) cfg.lightsEnabled = v->AsBool(cfg.lightsEnabled);
            if (auto* v = root.Find("SyncRamWithMotherboard")) cfg.syncRamWithMotherboard = v->AsBool(cfg.syncRamWithMotherboard);
            if (auto* v = root.Find("MbMode")) cfg.mbMode = v->AsString(cfg.mbMode);
            if (auto* v = root.Find("MbColorHex")) cfg.mbColorHex = v->AsString(cfg.mbColorHex);
            if (auto* v = root.Find("MbBrightness")) cfg.mbBrightness = v->AsInt(cfg.mbBrightness);
            if (auto* v = root.Find("MbSpeed")) cfg.mbSpeed = v->AsInt(cfg.mbSpeed);

            if (auto* v = root.Find("RamEnabled")) cfg.ramEnabled = v->AsBool(cfg.ramEnabled);
            if (auto* v = root.Find("RamMode")) cfg.ramMode = v->AsString(cfg.ramMode);
            if (auto* v = root.Find("RamColorHex")) cfg.ramColorHex = v->AsString(cfg.ramColorHex);
            if (auto* v = root.Find("RamBrightness")) cfg.ramBrightness = v->AsInt(cfg.ramBrightness);
            if (auto* v = root.Find("RamSpeed")) cfg.ramSpeed = v->AsInt(cfg.ramSpeed);

            if (auto* v = root.Find("SyncKbWithMotherboard")) cfg.syncKbWithMotherboard = v->AsBool(cfg.syncKbWithMotherboard);
            if (auto* v = root.Find("KbEnabled")) cfg.kbEnabled = v->AsBool(cfg.kbEnabled);
            if (auto* v = root.Find("KbMode")) cfg.kbMode = v->AsString(cfg.kbMode);
            if (auto* v = root.Find("KbColorHex")) cfg.kbColorHex = v->AsString(cfg.kbColorHex);
            if (auto* v = root.Find("KbBrightness")) cfg.kbBrightness = v->AsInt(cfg.kbBrightness);
            if (auto* v = root.Find("KbSpeed")) cfg.kbSpeed = v->AsInt(cfg.kbSpeed);

            if (auto* v = root.Find("FanProfile")) cfg.fanProfile = v->AsString(cfg.fanProfile);
            if (auto* v = root.Find("CustomChannels"); v && v->type == JsonValue::Type::Array) {
                for (size_t i = 0; i < v->arr.size() && i < 6; i++) {
                    const auto& o = v->arr[i];
                    if (o.type != JsonValue::Type::Object) continue;
                    int idx = (int)i;
                    if (auto* fIdx = o.Find("Index")) idx = fIdx->AsInt((int)i);
                    if (idx < 0 || idx >= 6) continue;
                    auto& ch = cfg.customChannels[idx];
                    if (auto* f = o.Find("Name")) ch.name = f->AsString(ch.name);
                    if (auto* f = o.Find("OverrideEnabled")) ch.overrideEnabled = f->AsBool(ch.overrideEnabled);
                    if (auto* f = o.Find("CustomManual")) ch.customManual = f->AsBool(ch.customManual);
                    if (auto* f = o.Find("ManualPercent")) ch.manualPercent = f->AsInt(ch.manualPercent);
                    if (auto* f = o.Find("StartTempC")) ch.startTempC = f->AsInt(ch.startTempC);
                    if (auto* f = o.Find("FullTempC")) ch.fullTempC = f->AsInt(ch.fullTempC);
                    if (auto* f = o.Find("StartPercent")) ch.startPercent = f->AsInt(ch.startPercent);
                }
            }
            cfg.Normalize();
            loaded = true;
        } else if (owned) {
            cfg.loadFailed = true;
            // Preserve corrupt config instead of silent overwrite
            SYSTEMTIME st = {};
            GetLocalTime(&st);
            wchar_t ts[32];
            std::swprintf(ts, 32, L"%04d%02d%02d-%02d%02d%02d",
                          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
            std::wstring backup = path + L".corrupt." + ts;
            CopyFileW(path.c_str(), backup.c_str(), FALSE);
        } else {
            cfg.loadFailed = true;
        }
    } else if (exists || !owned) {
        cfg.loadFailed = true;
    }

    if (!loaded && !exists && owned) {
        cfg.Normalize();
        std::string ignored;
        cfg.Save(ignored);
    }
    if (owned) ReleaseMutex(mtx.Get());
    return cfg;
}

bool AppConfig::Save(std::string& err) {
    Normalize();
    JsonValue root = JsonValue::MakeObject();
    root.Set("Theme", JsonValue::MakeString(theme));
    root.Set("PollIntervalSeconds", JsonValue::MakeInt(pollIntervalSeconds));
    root.Set("MousePollIntervalSeconds", JsonValue::MakeInt(mousePollIntervalSeconds));
    root.Set("ApplyOnStartup", JsonValue::MakeBool(applyOnStartup));

    JsonValue dpis = JsonValue::MakeArray();
    for (int i = 0; i < 5; i++) dpis.Push(JsonValue::MakeInt(dpiPresets[i]));
    root.Set("DpiPresets", std::move(dpis));
    root.Set("DefaultDpiIndex", JsonValue::MakeInt(defaultDpiIndex));
    root.Set("PreferredReportRateHz", JsonValue::MakeInt(preferredReportRateHz));
    root.Set("LowBatteryThreshold", JsonValue::MakeInt(lowBatteryThreshold));

    root.Set("LightsEnabled", JsonValue::MakeBool(lightsEnabled));
    root.Set("SyncRamWithMotherboard", JsonValue::MakeBool(syncRamWithMotherboard));
    root.Set("MbMode", JsonValue::MakeString(mbMode));
    root.Set("MbColorHex", JsonValue::MakeString(mbColorHex));
    root.Set("MbBrightness", JsonValue::MakeInt(mbBrightness));
    root.Set("MbSpeed", JsonValue::MakeInt(mbSpeed));

    root.Set("RamEnabled", JsonValue::MakeBool(ramEnabled));
    root.Set("RamMode", JsonValue::MakeString(ramMode));
    root.Set("RamColorHex", JsonValue::MakeString(ramColorHex));
    root.Set("RamBrightness", JsonValue::MakeInt(ramBrightness));
    root.Set("RamSpeed", JsonValue::MakeInt(ramSpeed));

    root.Set("SyncKbWithMotherboard", JsonValue::MakeBool(syncKbWithMotherboard));
    root.Set("KbEnabled", JsonValue::MakeBool(kbEnabled));
    root.Set("KbMode", JsonValue::MakeString(kbMode));
    root.Set("KbColorHex", JsonValue::MakeString(kbColorHex));
    root.Set("KbBrightness", JsonValue::MakeInt(kbBrightness));
    root.Set("KbSpeed", JsonValue::MakeInt(kbSpeed));

    root.Set("FanProfile", JsonValue::MakeString(fanProfile));
    JsonValue chs = JsonValue::MakeArray();
    for (int i = 0; i < 6; i++) {
        JsonValue c = JsonValue::MakeObject();
        c.Set("Index", JsonValue::MakeInt(customChannels[i].index));
        c.Set("Name", JsonValue::MakeString(customChannels[i].name));
        c.Set("OverrideEnabled", JsonValue::MakeBool(customChannels[i].overrideEnabled));
        c.Set("CustomManual", JsonValue::MakeBool(customChannels[i].customManual));
        c.Set("ManualPercent", JsonValue::MakeInt(customChannels[i].manualPercent));
        c.Set("StartTempC", JsonValue::MakeInt(customChannels[i].startTempC));
        c.Set("FullTempC", JsonValue::MakeInt(customChannels[i].fullTempC));
        c.Set("StartPercent", JsonValue::MakeInt(customChannels[i].startPercent));
        chs.Push(std::move(c));
    }
    root.Set("CustomChannels", std::move(chs));

    UniqueHandle mtx(CreateMutexW(nullptr, FALSE, L"Local\\CheCore_Config_Mutex"));
    DWORD wr = mtx.Valid() ? WaitForSingleObject(mtx.Get(), 2000) : WAIT_FAILED;
    bool owned = (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED);
    if (!owned) {
        err = "配置文件正在使用，请稍后重试";
        return false;
    }
    bool ok = WriteFileAtomicUtf8(GetConfigPath(), DumpJson(root, true), err);
    if (ok) loadFailed = false;
    if (owned) ReleaseMutex(mtx.Get());
    return ok;
}

} // namespace checore
