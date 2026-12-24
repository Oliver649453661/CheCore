#include "panel/app.hpp"
#include "hardware/hardware_hub.hpp"
#include "tray/daemon.hpp"
#include "core/types.hpp"
#include "core/util.hpp"
#include <windows.h>
#include <shellapi.h>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <string>
#include <vector>

namespace {

using namespace checore;

void EnablePerMonitorDpiV2() {
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        auto pSetCtx = reinterpret_cast<BOOL(WINAPI*)(HANDLE)>(reinterpret_cast<void*>(GetProcAddress(u32, "SetProcessDpiAwarenessContext")));
        if (pSetCtx && pSetCtx((HANDLE)(intptr_t)-4)) return;
        auto pSetAware = reinterpret_cast<BOOL(WINAPI*)()>(reinterpret_cast<void*>(GetProcAddress(u32, "SetProcessDPIAware")));
        if (pSetAware) pSetAware();
    }
}

bool SignalExistingInstance() {
    UniqueHandle ev(OpenEventW(EVENT_MODIFY_STATE, FALSE, kShowFlyoutEvent));
    if (!ev.Valid()) return false;
    SetEvent(ev.Get());
    return true;
}

void WaitForParentExit(DWORD pid, DWORD timeoutMs) {
    if (pid == 0) return;
    UniqueHandle p(OpenProcess(SYNCHRONIZE, FALSE, pid));
    if (p.Valid()) WaitForSingleObject(p.Get(), timeoutMs);
}

std::wstring FindFlagValue(const std::vector<std::wstring>& args, const wchar_t* flag) {
    for (size_t i = 0; i + 1 < args.size(); i++) {
        if (_wcsicmp(args[i].c_str(), flag) == 0) return args[i + 1];
    }
    return {};
}

bool HasFlag(const std::vector<std::wstring>& args, const wchar_t* flag) {
    for (const auto& a : args) {
        if (_wcsicmp(a.c_str(), flag) == 0) return true;
    }
    return false;
}

void PrintStdoutUtf8(const std::string& text) {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!hOut || hOut == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(hOut, text.data(), (DWORD)text.size(), &written, nullptr);
}

void PrintStderrUtf8(const std::string& text) {
    HANDLE hErr = GetStdHandle(STD_ERROR_HANDLE);
    if (!hErr || hErr == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(hErr, text.data(), (DWORD)text.size(), &written, nullptr);
}

bool TryParseIntStrict(const std::wstring& s, int& out) {
    if (s.empty()) return false;
    size_t i = (s[0] == L'+' || s[0] == L'-') ? 1 : 0;
    if (i >= s.size()) return false;
    for (; i < s.size(); ++i) {
        if (s[i] < L'0' || s[i] > L'9') return false;
    }
    wchar_t* end = nullptr;
    long v = std::wcstol(s.c_str(), &end, 10);
    if (!end || *end != L'\0' || v < INT_MIN || v > INT_MAX) return false;
    out = (int)v;
    return true;
}

bool IsVerifiedDaemonWindow(HWND hw, uint32_t expectedPid) {
    if (!hw || !IsWindow(hw)) return false;
    DWORD pid = 0;
    if (expectedPid && (!GetWindowThreadProcessId(hw, &pid) || pid != expectedPid)) return false;
    wchar_t cls[32]{};
    return GetClassNameW(hw, cls, 32) > 0 && std::wcscmp(cls, L"CheCore_Daemon_Wnd") == 0;
}

bool IsVerifiedPanelWindow(HWND hw) {
    if (!hw || !IsWindow(hw)) return false;
    wchar_t cls[32]{};
    return GetClassNameW(hw, cls, 32) > 0 && std::wcscmp(cls, L"CheCore_D2D_Panel") == 0;
}

// Only notify after the atomic save. No pointers or untrusted setting values
// travel in the message, and a panel need not keep watching the config file.
void NotifyLightingChanged() {
    SnapshotShmClient shm;
    SharedSnapshotShm cur{};
    if (!shm.OpenReadOnly() || !shm.ReadCopy(cur)) return;
    HWND daemon = reinterpret_cast<HWND>(uintptr_t(cur.daemonHwnd));
    HWND panel = reinterpret_cast<HWND>(uintptr_t(cur.panelHwnd));
    if (IsVerifiedDaemonWindow(daemon, cur.daemonPid)) PostMessageW(daemon, WM_APP_SYNC_FROM_PANEL, 0, 0);
    if (IsVerifiedPanelWindow(panel)) PostMessageW(panel, WM_APP_RELOAD_LIGHTING, 0, 0);
}

void SyncDaemonTelemetry(SnapshotShmClient& shm, bool configChanged = false) {
    SharedSnapshotShm cur{};
    if (!shm.ReadCopy(cur)) return;
    HWND dh = reinterpret_cast<HWND>((uintptr_t)cur.daemonHwnd);
    if (IsVerifiedDaemonWindow(dh, cur.daemonPid))
        PostMessageW(dh, WM_APP_SYNC_FROM_PANEL, configChanged ? 0 : 1, 0);
}

int RunCli(const std::vector<std::wstring>& args) {
    std::string cmd = ToLowerAscii(WideToUtf8(args[0]));

    if (cmd == "--panel") {
        int ax = _wtoi(FindFlagValue(args, L"--anchor-x").c_str());
        int ay = _wtoi(FindFlagValue(args, L"--anchor-y").c_str());
        D2dPanelApp panel(ax, ay);
        return panel.RunInteractive();
    }

    if (cmd == "--render-preview" && args.size() >= 2) {
        std::wstring pngPath = args[1];
        std::string theme =
            args.size() >= 3 && !args[2].starts_with(L"--") ? ToLowerAscii(WideToUtf8(args[2])) : "dark";
        bool expanded = HasFlag(args, L"--expanded");
        auto name = ToLowerAscii(WideToUtf8(FindFlagValue(args, L"--page")));
        if ((!name.empty() && name != "mouse" && name != "keyboard" && name != "cooling" && name != "lighting") ||
            (theme != "dark" && theme != "light"))
            return 2;
        const auto page = name == "keyboard"   ? panel::Page::Keyboard
                          : name == "cooling"  ? panel::Page::Cooling
                          : name == "lighting" ? panel::Page::Lighting
                                               : panel::Page::Mouse;
        auto dpiArg = FindFlagValue(args, L"--dpi");
        if ((HasFlag(args, L"--page") && name.empty()) ||
            (HasFlag(args, L"--dpi") &&
             (dpiArg.empty() || dpiArg.find_first_not_of(L"0123456789") != std::wstring::npos)))
            return 2;
        int dpi = dpiArg.empty() ? 144 : _wtoi(dpiArg.c_str());
        if (dpi < 96 || dpi > 384) return 2;
        std::string color;
        if (HasFlag(args, L"--color")) {
            color = ToLowerAscii(WideToUtf8(FindFlagValue(args, L"--color")));
            if (color != "off") color = AppConfig::NormalizeHex(color, "");
            if (color.empty()) return 2;
        }
        bool ok = D2dPanelApp::RenderPreviewToPng(pngPath, theme, expanded, dpi, page, HasFlag(args, L"--offline"),
                                                  color);
        PrintStdoutUtf8(ok ? ("RENDERED_OK: " + WideToUtf8(pngPath) + "\r\n") : "RENDER_FAILED\r\n");
        return ok ? 0 : 1;
    }

    if (cmd == "--bench-ui") {
        auto report = D2dPanelApp::RunUiBenchmark(144.0);
        PrintStdoutUtf8(report);
        return report.find("OK_LIVE") != std::string::npos && report.find("wakeOk=YES") != std::string::npos ? 0
                                                                                                             : 1;
    }

    if (cmd == "--bench-backend") {
        LARGE_INTEGER freq = {};
        QueryPerformanceFrequency(&freq);
        auto nowUs = [&]() {
            LARGE_INTEGER t = {};
            QueryPerformanceCounter(&t);
            return (double)t.QuadPart * 1e6 / (double)freq.QuadPart;
        };

        // 1. Kernel BootSessionId (1000x)
        AcpiWmiBridge wmi;
        std::string bootId;
        double t0 = nowUs();
        for (int i = 0; i < 1000; ++i) wmi.ReadLastBootUpTime(bootId);
        double bootIdUs = (nowUs() - t0) / 1000.0;

        // 2. Cached IsAdministrator + GetExePath (100,000x)
        volatile size_t sink = 0;
        t0 = nowUs();
        for (int i = 0; i < 100000; ++i) {
            sink = sink + (IsAdministrator() ? 1 : 0) + GetExeDir().size();
        }
        double cachedSysUs = (nowUs() - t0) / 100000.0;

        // 3. HardwareHub live read-only probes (Cold vs Warm)
        HardwareHub hub;
        t0 = nowUs();
        MouseSnapshot mCold = hub.ReadMouseSnapshot(true);
        double mouseColdMs = (nowUs() - t0) / 1000.0;

        t0 = nowUs();
        MouseSnapshot mWarm;
        for (int i = 0; i < 5; ++i) mWarm = hub.ReadMouseSnapshot(false);
        double mouseWarmMs = (nowUs() - t0) / 5000.0;

        t0 = nowUs();
        KeyboardSnapshot kbCold = hub.ReadKeyboardSnapshot(true, false);
        double kbColdMs = (nowUs() - t0) / 1000.0;

        t0 = nowUs();
        SystemSnapshot mbCold = hub.ReadMotherboardSnapshot(true);
        double mbColdMs = (nowUs() - t0) / 1000.0;

        t0 = nowUs();
        SystemSnapshot mbWarm;
        for (int i = 0; i < 5; ++i) mbWarm = hub.ReadMotherboardSnapshot(false);
        double mbWarmMs = (nowUs() - t0) / 5000.0;

        t0 = nowUs();
        SystemSnapshot fullWarm = hub.ReadFullSnapshot(false);
        double fullWarmMs = (nowUs() - t0) / 1000.0;

        char buf[2048];
        std::snprintf(buf, sizeof(buf),
            "BootSessionId(1k):    %.2f us/call (%s)\r\n"
            "SysHelpers(100k):     %.4f us/call (admin=%d, sink=%zu)\r\n"
            "MouseColdProbe:       %.2f ms (conn=%d, %s, bat=%d%%, dpi=%d, rate=%dHz, slot1=%d)\r\n"
            "MouseWarmPoll(5x):    %.2f ms/poll (bat=%d%%, dpi=%d, rate=%dHz)\r\n"
            "KeyboardColdProbe:    %.2f ms (conn=%d, asleep=%d, %s, eff=%d, bri=%d, sleep=%dm)\r\n"
            "MbColdProbe:          %.2f ms (rgb=%d %s, fans=%d, ram=%d)\r\n"
            "MbWarmPoll(5x):       %.2f ms/poll (cpu=%dC, sys=%dC, vrm=%dC, pch=%dC)\r\n"
            "FullWarmParallel:     %.2f ms (mouse=%d, rgb=%d, kb=%d)\r\n",
            bootIdUs, bootId.c_str(),
            cachedSysUs, IsAdministrator() ? 1 : 0, (size_t)sink,
            mouseColdMs, mCold.connected ? 1 : 0, mCold.deviceName.c_str(),
            mCold.batteryPercent, mCold.currentDpi, mCold.currentReportRateHz, mCold.hasSlot1Data ? 1 : 0,
            mouseWarmMs, mWarm.batteryPercent, mWarm.currentDpi, mWarm.currentReportRateHz,
            kbColdMs, kbCold.connected ? 1 : 0, kbCold.asleep ? 1 : 0, kbCold.deviceName.c_str(),
            kbCold.effectId, kbCold.brightness, kbCold.sleepMinutes,
            mbColdMs, mbCold.motherboardRgb.connected ? 1 : 0, mbCold.motherboardRgb.firmwareVersion.c_str(),
            mbCold.fans.connected ? 1 : 0, mbCold.ramRgb.available ? 1 : 0,
            mbWarmMs, mbWarm.fans.cpuTempC, mbWarm.fans.systemTempC, mbWarm.fans.vrmTempC, mbWarm.fans.pchTempC,
            fullWarmMs, fullWarm.mouse.connected ? 1 : 0, fullWarm.motherboardRgb.connected ? 1 : 0,
            fullWarm.keyboard.connected ? 1 : 0);

        std::string report(buf);
        // 4. Print verified Ryzen 7 7700 + B650M fan preset duty curves
        const char* profs[3] = { "silent", "standard", "turbo" };
        for (const char* pr : profs) {
            auto pc = SuperIoFanController::GetRecommendedPreset(pr, 0);
            auto ps = SuperIoFanController::GetRecommendedPreset(pr, 1);
            auto duty = [](const SuperIoFanController::ProfilePreset& p, int t) {
                if (t <= p.startTempC) return p.startPercent;
                if (t >= p.fullTempC) return 100;
                return p.startPercent + (int)std::lround((100.0 - p.startPercent) * (t - p.startTempC) / (p.fullTempC - p.startTempC));
            };
            char line[256];
            std::snprintf(line, sizeof(line),
                "Preset %-8s CPU(%d->%dC@%d%% d=%dC Bank2Smooth): 45C=%d%% 52C=%d%% 60C=%d%% 68C=%d%% 78C=%d%% | "
                "SYS(%d->%dC@%d%% d=%dC): 31C=%d%% 38C=%d%% 46C=%d%% 54C=%d%%\r\n",
                pr, pc.startTempC, pc.fullTempC, pc.startPercent, pc.deltaC,
                duty(pc, 45), duty(pc, 52), duty(pc, 60), duty(pc, 68), duty(pc, 78),
                ps.startTempC, ps.fullTempC, ps.startPercent, ps.deltaC,
                duty(ps, 31), duty(ps, 38), duty(ps, 46), duty(ps, 54));
            report += line;
        }
        PrintStdoutUtf8(report);
        return 0;
    }

    if (cmd == "--apply-saved") {
        AppConfig cfg = AppConfig::Load();
        HardwareHub hub;
        SnapshotShmClient shm;
        shm.OpenOrCreate(false);
        SystemSnapshot mb = hub.ReadMotherboardSnapshot(true);
        if (!cfg.loadFailed) {
            hub.ApplyLighting(LightingRequest::FromConfig(cfg, false));
            KeyboardSnapshot appliedKb;
            if (hub.GetLastKeyboardSnapshot(appliedKb)) shm.WriteKeyboard(appliedKb);
            if (mb.isAdmin && ToLowerAscii(cfg.fanProfile) != "bios") {
                std::string ignored;
                hub.ApplyFanProfile(cfg.fanProfile, cfg.customChannels, ignored);
            }
            mb = hub.ReadMotherboardSnapshot(false);
        }
        shm.WriteMotherboard(mb, false);
        SyncDaemonTelemetry(shm, false);
        return cfg.loadFailed ? 1 : 0;
    }

    if (cmd == "--refresh-mb") {
        HardwareHub hub;
        SnapshotShmClient shm;
        shm.OpenOrCreate(false);
        SystemSnapshot mb = hub.ReadMotherboardSnapshot(true);
        shm.WriteMotherboard(mb, false);
        SyncDaemonTelemetry(shm, false);
        return 0;
    }

    if (cmd == "--restore-safe") {
        HardwareHub hub;
        hub.RestoreSafeOnExit();
        return 0;
    }

    // Standard CLI commands
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        SetConsoleOutputCP(CP_UTF8);
    }

    HardwareHub hub;

    if (cmd == "--probe" || cmd == "-p") {
        JsonValue report = hub.RunFullProbeJson();
        std::string json = DumpJson(report, false) + "\r\n";
        std::wstring outPath = FindFlagValue(args, L"--out");
        if (!outPath.empty()) {
            std::string err;
            if (!WriteFileAtomicUtf8(outPath, json, err)) {
                PrintStderrUtf8("ERR: " + err + "\r\n");
                return 1;
            }
            return 0;
        }
        PrintStdoutUtf8(json);
        return 0;
    }

    if (cmd == "--set-dpi" && args.size() >= 2) {
        int dpi = 0;
        if (!TryParseIntStrict(args[1], dpi) || dpi < 100 || dpi > 25600) {
            PrintStderrUtf8("ERR: 无效 DPI，范围 100–25600\r\n");
            return 2;
        }
        dpi = ((dpi + 25) / 50) * 50;
        std::string err;
        bool ok = hub.SetMouseDpi(dpi, err);
        if (ok) {
            SnapshotShmClient shm;
            if (shm.OpenOrCreate(false)) {
                shm.WriteMouseSetting(dpi, 0);
                SyncDaemonTelemetry(shm, false);
            }
        }
        PrintStdoutUtf8(ok ? ("OK: DPI=" + std::to_string(dpi) + "\r\n") : ("ERR: " + err + "\r\n"));
        return ok ? 0 : 1;
    }

    if (cmd == "--set-rate" && args.size() >= 2) {
        int hz = 0;
        if (!TryParseIntStrict(args[1], hz) || (hz != 125 && hz != 250 && hz != 500 && hz != 1000)) {
            PrintStderrUtf8("ERR: 无效回报率，有效值 125 | 250 | 500 | 1000\r\n");
            return 2;
        }
        std::string err;
        bool ok = hub.SetMouseReportRateHz(hz, err);
        if (ok) {
            AppConfig cfg = AppConfig::Load();
            if (!cfg.loadFailed) {
                cfg.preferredReportRateHz = hz;
                std::string ignored;
                cfg.Save(ignored);
            }
            SnapshotShmClient shm;
            if (shm.OpenOrCreate(false)) {
                shm.WriteMouseSetting(0, hz);
                SyncDaemonTelemetry(shm, !cfg.loadFailed);
            }
        }
        PrintStdoutUtf8(ok ? ("OK: Rate=" + std::to_string(hz) + "Hz\r\n") : ("ERR: " + err + "\r\n"));
        return ok ? 0 : 1;
    }

    if (cmd == "--diag-ram") {
        AppConfig cfg = AppConfig::Load();
        std::string hex = (args.size() >= 2 && args[1][0] == L'#') ? WideToUtf8(args[1]) : cfg.ramColorHex;
        JsonValue data = hub.RamRgb().DiagnoseAndTestApply(hex, cfg.ramBrightness);
        std::string json = DumpJson(data, false) + "\r\n";
        std::wstring outPath = FindFlagValue(args, L"--out");
        if (!outPath.empty()) {
            std::string err;
            if (!WriteFileAtomicUtf8(outPath, json, err)) {
                PrintStderrUtf8("ERR: " + err + "\r\n");
                return 1;
            }
            return 0;
        }
        PrintStdoutUtf8(json);
        return 0;
    }

    if (cmd == "--lights-off" || cmd == "--lights-on") {
        AppConfig cfg = AppConfig::Load();
        if (cfg.loadFailed) {
            PrintStderrUtf8("ERR: 无法安全读取现有 config.json，已中止覆盖\r\n");
            return 1;
        }
        cfg.SetLightsEnabled(cmd == "--lights-on");
        std::string saveErr;
        if (!cfg.Save(saveErr)) {
            PrintStderrUtf8("ERR: " + saveErr + "\r\n");
            return 1;
        }
        LightingApplyResult res = hub.ApplyLighting(LightingRequest::FromConfig(cfg, false));
        KeyboardSnapshot appliedKb;
        if (hub.GetLastKeyboardSnapshot(appliedKb)) {
            SnapshotShmClient shm;
            if (shm.OpenOrCreate(false)) shm.WriteKeyboard(appliedKb);
        }
        NotifyLightingChanged();
        std::string lbl = cfg.lightsEnabled ? "Lights on" : "Lights off";
        PrintStdoutUtf8((res.AllSucceeded() ? "OK: " : "ERR: ") + res.BuildStatusSummary(lbl) + "\r\n");
        return res.AllSucceeded() ? 0 : 1;
    }

    if (cmd == "--rgb" && args.size() >= 3) {
        const auto color = AppConfig::NormalizeHex(WideToUtf8(args[2]), "");
        if (color.empty()) {
            PrintStderrUtf8("ERR: expected #RRGGBB\r\n");
            return 2;
        }
        int briVal = -1, spdVal = -1;
        if (args.size() >= 4 && !args[3].starts_with(L"--")) {
            if (!TryParseIntStrict(args[3], briVal) || briVal < 0 || briVal > 100) {
                PrintStderrUtf8("ERR: 亮度范围 0–100\r\n");
                return 2;
            }
        }
        if (args.size() >= 5 && !args[4].starts_with(L"--")) {
            if (!TryParseIntStrict(args[4], spdVal) || spdVal < 1 || spdVal > 6) {
                PrintStderrUtf8("ERR: 速度范围 1–6\r\n");
                return 2;
            }
        }
        AppConfig cfg = AppConfig::Load();
        if (cfg.loadFailed) {
            PrintStderrUtf8("ERR: 无法安全读取现有 config.json，已中止覆盖\r\n");
            return 1;
        }
        std::string mode = WideToUtf8(args[1]);
        cfg.lightsEnabled = (ToLowerAscii(mode) != "off");
        cfg.mbMode = mode;
        cfg.mbColorHex = color;
        if (briVal >= 0) cfg.mbBrightness = briVal;
        if (spdVal >= 1) cfg.mbSpeed = spdVal;
        bool saveFlash = HasFlag(args, L"--save");
        std::string saveErr;
        if (!cfg.Save(saveErr)) {
            PrintStderrUtf8("ERR: " + saveErr + "\r\n");
            return 1;
        }
        LightingApplyResult res = hub.ApplyLighting(
            LightingRequest::FromConfig(cfg, saveFlash, true, true, cfg.syncKbWithMotherboard || !cfg.lightsEnabled));
        KeyboardSnapshot appliedKb;
        if (hub.GetLastKeyboardSnapshot(appliedKb)) {
            SnapshotShmClient shm;
            if (shm.OpenOrCreate(false)) shm.WriteKeyboard(appliedKb);
        }
        NotifyLightingChanged();
        PrintStdoutUtf8((res.AllSucceeded() ? "OK: " : "ERR: ") + res.BuildStatusSummary("RGB applied") + "\r\n");
        return res.AllSucceeded() ? 0 : 1;
    }

    if (cmd == "--kb-rgb" && args.size() >= 2) {
        std::string mode = WideToUtf8(args[1]);
        const bool turnOff = (ToLowerAscii(mode) == "off");
        std::string color;
        if (!turnOff && args.size() >= 3 && !args[2].starts_with(L"--")) {
            color = AppConfig::NormalizeHex(WideToUtf8(args[2]), "");
            if (color.empty()) {
                PrintStderrUtf8("ERR: expected #RRGGBB\r\n");
                return 2;
            }
        }
        int briVal = -1, spdVal = -1;
        if (!turnOff && args.size() >= 4 && !args[3].starts_with(L"--")) {
            if (!TryParseIntStrict(args[3], briVal) || briVal < 0 || briVal > 100) {
                PrintStderrUtf8("ERR: 键盘亮度范围 0–100\r\n");
                return 2;
            }
        }
        if (!turnOff && args.size() >= 5 && !args[4].starts_with(L"--")) {
            if (!TryParseIntStrict(args[4], spdVal) || spdVal < 1 || spdVal > 5) {
                PrintStderrUtf8("ERR: 键盘速度范围 1–5\r\n");
                return 2;
            }
        }
        AppConfig cfg = AppConfig::Load();
        if (cfg.loadFailed) {
            PrintStderrUtf8("ERR: 无法安全读取现有 config.json，已中止覆盖\r\n");
            return 1;
        }
        if (!color.empty()) cfg.kbColorHex = color;
        cfg.syncKbWithMotherboard = false;
        cfg.kbEnabled = !turnOff;
        if (!turnOff) {
            cfg.lightsEnabled = true;
            cfg.kbMode = mode;
            if (briVal >= 0)
                cfg.kbBrightness = briVal;
            else if (cfg.kbBrightness == 0)
                cfg.kbBrightness = 100;
            if (spdVal >= 1) cfg.kbSpeed = spdVal;
        }
        std::string saveErr;
        if (!cfg.Save(saveErr)) {
            PrintStderrUtf8("ERR: " + saveErr + "\r\n");
            return 1;
        }
        LightingApplyResult res = hub.ApplyLighting(LightingRequest::FromConfig(cfg, false, false, false, true));
        KeyboardSnapshot appliedKb;
        if (hub.GetLastKeyboardSnapshot(appliedKb)) {
            SnapshotShmClient shm;
            if (shm.OpenOrCreate(false)) shm.WriteKeyboard(appliedKb);
        }
        NotifyLightingChanged();
        PrintStdoutUtf8((res.kbOk ? "OK: " : "ERR: ") + res.BuildStatusSummary("Keyboard RGB applied") + "\r\n");
        return res.kbOk ? 0 : 1;
    }

    if (cmd == "--fan-profile" && args.size() >= 2) {
        std::string canonical;
        std::string rawProf = WideToUtf8(args[1]);
        if (!AppConfig::TryParseFanProfile(rawProf, canonical)) {
            PrintStderrUtf8("ERR: 无效的风扇档位 \"" + rawProf + "\"，有效值: Bios | Silent | Standard | Turbo | Full | Custom\r\n");
            return 2;
        }
        AppConfig cfg = AppConfig::Load();
        std::string err;
        bool ok = hub.ApplyFanProfile(canonical, cfg.customChannels, err);
        if (ok) {
            if (!cfg.loadFailed) {
                cfg.fanProfile = canonical;
                std::string ignored;
                cfg.Save(ignored);
            }
            SnapshotShmClient shm;
            if (shm.OpenOrCreate(false)) {
                SystemSnapshot mb = hub.ReadMotherboardSnapshot(false);
                shm.WriteMotherboard(mb, false);
                SyncDaemonTelemetry(shm, !cfg.loadFailed);
            }
            PrintStdoutUtf8("OK: Fan profile " + canonical + "\r\n");
            return 0;
        }
        PrintStderrUtf8("ERR: " + err + "\r\n");
        return 1;
    }

    PrintStdoutUtf8(
        "CheCore Native C++20 Control Center CLI:\r\n"
        "  --probe [--out file.json]                   Probe Mouse HID++, Keyboard HID, IT5701, IT8689E & DDR5\r\n"
        "  --set-dpi <100..25600>                      Set Logitech mouse DPI\r\n"
        "  --set-rate <125|250|500|1000>               Set Logitech mouse polling rate (Hz)\r\n"
        "  --lights-off | --lights-on                  Master toggle motherboard, RAM & keyboard lights\r\n"
        "  --rgb <mode> <#RRGGBB> [bri] [spd] [--save] Set RGB effect (bri 0..100, spd 1..6)\r\n"
        "  --kb-rgb <mode|Off> [#RRGGBB] [bri] [spd]   Set ilovbee B87 keyboard RGB independently (spd 1..5)\r\n"
        "  --fan-profile <Bios|Silent|Standard|Turbo|Full|Custom>\r\n"
        "  --diag-ram [#RRGGBB] [--out file.json]      Diagnose ENE 6K5830 DDR5 RAM RGB\r\n"
        "  --render-preview <png> <light|dark> [--page mouse|keyboard|cooling|lighting] [--color #RRGGBB|off] [--expanded] [--offline] [--dpi "
        "N]\r\n"
        "  --bench-ui | --bench-backend                Run UI / hardware latency & memory benchmarks\r\n");
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    EnablePerMonitorDpiV2();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args;
    if (argv) {
        for (int i = 1; i < argc; i++) args.emplace_back(argv[i]);
        LocalFree(argv);
    }

    bool isStartup = false;
    bool skipElevate = false;
    DWORD waitPid = 0;

    if (!args.empty()) {
        std::string first = ToLowerAscii(WideToUtf8(args[0]));
        if (first == "--startup") {
            isStartup = true;
            skipElevate = true;
        } else if (first == "--elevated" || first == "--no-elevate") {
            skipElevate = true;
            std::wstring wp = FindFlagValue(args, L"--wait-pid");
            if (!wp.empty()) {
                bool digitsOnly = true;
                for (wchar_t ch : wp) {
                    if (ch < L'0' || ch > L'9') {
                        digitsOnly = false;
                        break;
                    }
                }
                if (digitsOnly) {
                    errno = 0;
                    wchar_t* end = nullptr;
                    unsigned long long ull = std::wcstoull(wp.c_str(), &end, 10);
                    if (errno == 0 && end && *end == L'\0' && ull > 0 && ull <= MAXDWORD) {
                        waitPid = static_cast<DWORD>(ull);
                    }
                }
            }
        } else {
            return RunCli(args);
        }
    }

    if (waitPid > 0) {
        WaitForParentExit(waitPid, 6000);
    } else if (!isStartup && SignalExistingInstance()) {
        // Check existing instance BEFORE triggering UAC
        return 0;
    }

    if (!skipElevate && !IsAdministrator()) {
        std::wstring exe = GetExePath();
        wchar_t argBuf[96];
        std::swprintf(argBuf, 96, L"--elevated --wait-pid %lu", (unsigned long)GetCurrentProcessId());
        if ((INT_PTR)ShellExecuteW(nullptr, L"runas", exe.c_str(), argBuf, nullptr, SW_SHOWNORMAL) > 32) {
            return 0;
        }
        // User declined UAC -> continue cleanly in user-mode (mouse + motherboard HID lighting still active)
    }

    UniqueHandle singleMtx(CreateMutexW(nullptr, TRUE, kSingleInstanceMutex));
    const DWORD mtxErr = GetLastError();
    if (!singleMtx.Valid()) {
        if (!isStartup) SignalExistingInstance();
        return mtxErr == ERROR_ACCESS_DENIED ? 0 : 1;
    }
    if (mtxErr == ERROR_ALREADY_EXISTS) {
        if (!isStartup) SignalExistingInstance();
        return 0;
    }

    TrayDaemon daemon(isStartup);
    return daemon.Run();
}
