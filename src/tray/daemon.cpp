#include "tray/daemon.hpp"
#include "tray/icon.hpp"
#include "core/theme.hpp"
#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <functional>
#include <utility>

namespace checore {

static constexpr UINT_PTR kTimerMousePoll = 101;
static constexpr UINT_PTR kTimerPowerResume = 103;
static constexpr GUID kDisplayStatus = {0x2b84c20e, 0xad23, 0x4ddf, {0x93,0xdb,0x05,0xff,0xbd,0x7e,0xfc,0xa5}};

static bool IsPanelWindow(HWND hw) {
    if (!hw || !IsWindow(hw)) return false;
    wchar_t cls[32]{};
    return GetClassNameW(hw, cls, 32) > 0 && std::wcscmp(cls, L"CheCore_D2D_Panel") == 0;
}

enum MenuCmdId : UINT {
    CMD_OPEN_PANEL = 1001,
    CMD_TOGGLE_LIGHTS = 1002,
    CMD_REFRESH_ALL = 1003,
    CMD_EXIT = 1004,
    CMD_DPI_BASE = 2000,   // 2000..2004
    CMD_RATE_BASE = 2100,  // 2100..2103
    CMD_FAN_BASE = 2200    // 2200..2204
};

static const int kMenuRates[4] = { 125, 250, 500, 1000 };
static const char* kFanIds[5] = { "Bios", "Silent", "Standard", "Turbo", "Full" };
static const wchar_t* kFanLabels[5] = { L"BIOS 默认", L"静音 (Silent)", L"标准 (Standard)", L"性能 (Turbo)", L"满速 (100%)" };

TrayDaemon::TrayDaemon(bool applySavedOnBoot)
    : _applySavedOnBoot(applySavedOnBoot) {}

TrayDaemon::~TrayDaemon() {
    ShutdownGracefully();
}

LRESULT CALLBACK TrayDaemon::WndProcThunk(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    TrayDaemon* self = reinterpret_cast<TrayDaemon*>(GetWindowLongPtrW(hw, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<TrayDaemon*>(cs->lpCreateParams);
        if (self) self->_hwnd = hw;
        SetWindowLongPtrW(hw, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self) return self->HandleMessage(hw, msg, wp, lp);
    return DefWindowProcW(hw, msg, wp, lp);
}

DWORD TrayDaemon::SpawnOneShotHelper(const std::wstring& args, bool waitForExit, DWORD waitMs, UniqueHandle* process) {
    std::wstring exe = GetExePath();
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> mutableCmd(cmd.begin(), cmd.end());
    mutableCmd.push_back(L'\0');

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe.c_str(), mutableCmd.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        DWORD pid = pi.dwProcessId;
        if (waitForExit) WaitForSingleObject(pi.hProcess, waitMs);
        if (process) process->Reset(pi.hProcess);
        else CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return pid;
    }
    return 0;
}

void TrayDaemon::AddTrayIcon() {
    _lightTaskbar = IsWindowsLightTheme(L"SystemUsesLightTheme");
    if (_trayHicon) { DestroyIcon(_trayHicon); _trayHicon = nullptr; }
    const auto lights = theme::Lights::FromConfig(_config);
    _trayHicon = CreateBatteryTrayIcon(_lastMouse, _config.lowBatteryThreshold, _lightTaskbar, lights);

    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = _hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = _trayHicon;
    wcsncpy(nid.szTip, L"CheCore — 正在检测设备...", _countof(nid.szTip) - 1);
    Shell_NotifyIconW(NIM_ADD, &nid);
}

static std::wstring MouseSummary(const MouseSnapshot& m) {
    if (!m.connected) return L"鼠标休眠或未连接";
    std::wstring summary = Utf8ToWide(m.deviceName);
    if (m.hasBattery) {
        summary += L"  " + std::to_wstring(m.batteryPercent) + L"%";
        if (m.IsCharging()) summary += L" 充电中";
    } else if (m.isWired)
        summary += L" · USB";
    if (m.hasDpi) summary += L" · " + std::to_wstring(m.currentDpi) + L" DPI";
    if (m.hasReportRate) summary += L" · " + std::to_wstring(m.currentReportRateHz) + L" Hz";
    return summary;
}

static std::wstring KeyboardSummary(const KeyboardSnapshot& kb) {
    if (!kb.connected && !kb.asleep) return {};
    std::wstring summary = Utf8ToWide(kb.deviceName);
    if (kb.connected && kb.hasBattery) {
        summary += L"  " + std::to_wstring(kb.batteryPercent) + L"%";
        if (kb.IsCharging()) summary += L" 充电中";
    } else if (kb.connected) {
        summary += kb.isWired ? L" · USB" : kb.isBluetooth ? L" · 蓝牙" : L" · 2.4G";
    } else {
        summary += L" · 休眠";
    }
    return summary;
}

void TrayDaemon::UpdateTrayIconAndTip(bool checkLowBattery) {
    SharedSnapshotShm snap = {};
    bool hasShm = _shm.ReadCopy(snap);

    std::wstring line1 = MouseSummary(_lastMouse);
    std::wstring kbLine = KeyboardSummary(_lastKeyboard);
    std::wstring line2;
    if (hasShm && snap.fansConnected) {
        wchar_t b2[64];
        std::swprintf(b2, 64, L"CPU %d°C · 灯光%ls", snap.cpuTempC, _config.lightsEnabled ? L"开" : L"关");
        line2 = b2;
    } else {
        line2 = _config.lightsEnabled ? L"灯光开" : L"灯光关";
    }

    std::wstring tip = kbLine.empty() ? (line1 + L"\n" + line2) : (line1 + L"\n" + kbLine + L" · " + line2);

    // Dirty-check icon signature to avoid redundant SDF rasterization, GDI icon allocs & Explorer RPCs
    const auto lights = theme::Lights::FromConfig(_config);
    const uint64_t iconSig = BatteryIconKey(_lastMouse, _config.lowBatteryThreshold, _lightTaskbar, lights);

    bool triggerLowWarn = false;
    bool triggerMouseLowKbFlash = false;
    std::wstring lowDeviceName;
    int lowPct = 0;
    if (checkLowBattery && _lastMouse.connected && _lastMouse.hasBattery) {
        bool discharging = (_lastMouse.chargingState == ChargingState::Discharging);
        if (discharging && _lastMouse.batteryPercent <= _config.lowBatteryThreshold) {
            if (!_lowBatteryNotified) {
                _lowBatteryNotified = true;
                triggerLowWarn = true;
                triggerMouseLowKbFlash = true;
                lowDeviceName = Utf8ToWide(_lastMouse.deviceName);
                lowPct = _lastMouse.batteryPercent;
            }
        } else if (_lastMouse.batteryPercent > _config.lowBatteryThreshold + 5) {
            _lowBatteryNotified = false;
        }
    }
    if (!triggerLowWarn && checkLowBattery && _lastKeyboard.connected && _lastKeyboard.hasBattery) {
        bool discharging = (_lastKeyboard.chargingState == ChargingState::Discharging);
        if (discharging && _lastKeyboard.batteryPercent <= _config.lowBatteryThreshold) {
            if (!_kbLowBatteryNotified) {
                _kbLowBatteryNotified = true;
                triggerLowWarn = true;
                lowDeviceName = Utf8ToWide(_lastKeyboard.deviceName);
                lowPct = _lastKeyboard.batteryPercent;
            }
        } else if (_lastKeyboard.batteryPercent > _config.lowBatteryThreshold + 5) {
            _kbLowBatteryNotified = false;
        }
    }

    const bool iconChanged = (_trayHicon == nullptr) || (iconSig != _lastIconSig);
    const bool tipChanged = (tip != _lastTipText);
    if (!iconChanged && !tipChanged && !triggerLowWarn) return;

    bool replacedIcon = false;
    HICON old = nullptr;
    if (iconChanged) {
        HICON nextIcon = CreateBatteryTrayIcon(_lastMouse, _config.lowBatteryThreshold, _lightTaskbar, lights);
        if (nextIcon) {
            old = _trayHicon;
            _trayHicon = nextIcon;
            _lastIconSig = iconSig;
            replacedIcon = true;
        }
    }
    _lastTipText = tip;

    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = _hwnd;
    nid.uID = 1;
    nid.uFlags = (replacedIcon ? NIF_ICON : 0) | (tipChanged ? NIF_TIP : 0);
    if (nid.uFlags == 0) nid.uFlags = NIF_TIP;
    nid.hIcon = _trayHicon;
    wcsncpy(nid.szTip, tip.c_str(), _countof(nid.szTip) - 1);

    if (triggerLowWarn) {
        nid.uFlags |= NIF_INFO;
        nid.dwInfoFlags = NIIF_WARNING;
        wcsncpy(nid.szInfoTitle, L"外设低电量提醒", _countof(nid.szInfoTitle) - 1);
        wchar_t msg[128];
        std::swprintf(msg, 128, L"%.64ls 剩余电量 %d%%，请及时充电。", lowDeviceName.c_str(), lowPct);
        wcsncpy(nid.szInfo, msg, _countof(nid.szInfo) - 1);
    }

    if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_APP_TRAY;
        Shell_NotifyIconW(NIM_ADD, &nid);
    }

    if (triggerMouseLowKbFlash && _lastKeyboard.connected && !_lastKeyboard.isBluetooth && _mouseQSignal.Valid()) {
        {
            std::lock_guard<std::mutex> lk(_mouseQMutex);
            _mouseQ.push([this]() { _keyboard.FlashLowBatteryAlert(); });
        }
        SetEvent(_mouseQSignal.Get());
    }

    if (old) DestroyIcon(old);
}

void TrayDaemon::ToggleOrOpenPanel(bool forceOpen) {
    SharedSnapshotShm cur = {};
    if (_shm.ReadCopy(cur)) {
        HWND panelHwnd = reinterpret_cast<HWND>((uintptr_t)cur.panelHwnd);
        if (IsPanelWindow(panelHwnd)) {
            if (!forceOpen) {
                PostMessageW(panelHwnd, WM_APP_CLOSE_PANEL, 0, 0);
            } else {
                SetForegroundWindow(panelHwnd);
            }
            return;
        }
        if (!forceOpen && cur.lastPanelClosedTick > 0 && (GetTickCount64() - cur.lastPanelClosedTick) < 220) {
            return; // smooth macOS-style click-away toggle
        }
    }

    // The child keeps the panel mutex briefly while draining writes; wait up to 300ms instead of dropping the click!
    if (_panelProcess.Valid()) {
        if (WaitForSingleObject(_panelProcess.Get(), 300) == WAIT_TIMEOUT) return;
        _panelProcess.Reset();
    }

    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(_hwnd);
    wchar_t args[160];
    std::swprintf(args, 160, L"--panel --anchor-x %ld --anchor-y %ld", (long)pt.x, (long)pt.y);
    DWORD childPid = SpawnOneShotHelper(args, false, 0, &_panelProcess);
    if (childPid != 0) AllowSetForegroundWindow(childPid);
}

void TrayDaemon::ShowContextMenu() {
    AppConfig loaded = AppConfig::Load();
    if (!loaded.loadFailed) _config = std::move(loaded);
    const bool menuToggleNextOn = !_config.lightsEnabled;
    int menuDpis[5];
    for (int i = 0; i < 5; ++i) menuDpis[i] = _config.dpiPresets[i];

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    std::wstring hdr = MouseSummary(_lastMouse);
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, hdr.c_str());
    std::wstring kbHdr = KeyboardSummary(_lastKeyboard);
    if (!kbHdr.empty()) AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, kbHdr.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_OPEN_PANEL, L"打开控制面板");

    if (HMENU dpiMenu = CreatePopupMenu()) {
        for (int i = 0; i < 5; i++) {
            wchar_t lbl[32];
            std::swprintf(lbl, 32, L"%d DPI", menuDpis[i]);
            UINT fl = MF_STRING;
            if (_lastMouse.connected && _lastMouse.hasDpi && _lastMouse.currentDpi == menuDpis[i])
                fl |= MF_CHECKED;
            AppendMenuW(dpiMenu, fl, CMD_DPI_BASE + i, lbl);
        }
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)dpiMenu, L"鼠标 DPI");
    }

    if (HMENU rrMenu = CreatePopupMenu()) {
        for (int i = 0; i < 4; i++) {
            wchar_t lbl[32];
            std::swprintf(lbl, 32, L"%d Hz", kMenuRates[i]);
            UINT fl = MF_STRING;
            if (_lastMouse.connected && _lastMouse.hasReportRate && _lastMouse.currentReportRateHz == kMenuRates[i])
                fl |= MF_CHECKED;
            AppendMenuW(rrMenu, fl, CMD_RATE_BASE + i, lbl);
        }
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)rrMenu, L"回报率");
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_TOGGLE_LIGHTS, _config.lightsEnabled ? L"一键全关灯" : L"恢复全部灯光");

    if (_isAdmin) {
        if (HMENU fanMenu = CreatePopupMenu()) {
            for (int i = 0; i < 5; i++) {
                UINT fl = MF_STRING;
                if (ToLowerAscii(_config.fanProfile) == ToLowerAscii(kFanIds[i])) fl |= MF_CHECKED;
                AppendMenuW(fanMenu, fl, CMD_FAN_BASE + i, kFanLabels[i]);
            }
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)fanMenu, L"主板风扇档位");
        }
    }

    AppendMenuW(menu, MF_STRING, CMD_REFRESH_ALL, L"重探全部硬件");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_EXIT, L"退出控制中心");

    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(_hwnd);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
                                pt.x, pt.y, _hwnd, nullptr);
    DestroyMenu(menu);
    if (!_hwnd) return;
    PostMessageW(_hwnd, WM_NULL, 0, 0);

    if (cmd == CMD_OPEN_PANEL) {
        ToggleOrOpenPanel(true);
    } else if (cmd == CMD_TOGGLE_LIGHTS) {
        if (SpawnOneShotHelper(menuToggleNextOn ? L"--lights-on" : L"--lights-off", false) != 0) {
            _config.SetLightsEnabled(menuToggleNextOn);
            UpdateTrayIconAndTip(false);
        }
    } else if (cmd == CMD_REFRESH_ALL) {
        EnqueueMouseRefresh(true);
        SpawnOneShotHelper(L"--refresh-mb", false);
    } else if (cmd == CMD_EXIT) {
        PostMessageW(_hwnd, WM_APP_EXIT_DAEMON, 0, 0);
    } else if (cmd >= CMD_DPI_BASE && cmd < CMD_DPI_BASE + 5 && _mouseQSignal.Valid()) {
        int dpi = menuDpis[cmd - CMD_DPI_BASE];
        {
            std::lock_guard<std::mutex> lk(_mouseQMutex);
            _mouseQ.push([this, dpi]() {
                std::string err;
                if (_mouse.SetDpi(dpi, err)) _shm.WriteMouseSetting(dpi, 0);
                _mouseRefreshPending = true;
            });
        }
        SetEvent(_mouseQSignal.Get());
    } else if (cmd >= CMD_RATE_BASE && cmd < CMD_RATE_BASE + 4 && _mouseQSignal.Valid()) {
        int hz = kMenuRates[cmd - CMD_RATE_BASE];
        {
            std::lock_guard<std::mutex> lk(_mouseQMutex);
            _mouseQ.push([this, hz]() {
                std::string err;
                if (_mouse.SetReportRateHz(hz, err)) {
                    _shm.WriteMouseSetting(0, hz);
                    auto config = AppConfig::Load();
                    if (!config.loadFailed) {
                        config.preferredReportRateHz = hz;
                        config.Save(err);
                    }
                }
                _mouseRefreshPending = true;
            });
        }
        SetEvent(_mouseQSignal.Get());
    } else if (cmd >= CMD_FAN_BASE && cmd < CMD_FAN_BASE + 5) {
        std::string prof = kFanIds[cmd - CMD_FAN_BASE];
        SpawnOneShotHelper(L"--fan-profile " + Utf8ToWide(prof), false);
    }
}

void TrayDaemon::EnqueueMouseRefresh(bool forceRescan) {
    if (forceRescan) _mouseForceRescan = true;
    _mouseRefreshPending = true;
    if (_mouseQSignal.Valid()) SetEvent(_mouseQSignal.Get());
}

void TrayDaemon::MouseWorkerLoop() {
    HANDLE waits[2] = { _stopEvent.Get(), _mouseQSignal.Get() };
    std::optional<b87::Scene> live;
    uint64_t generation = 0;
    ULONGLONG due = 0;
    while (true) {
        std::function<void()> task;
        bool doRefresh = false;
        bool force = false;
        {
            std::lock_guard<std::mutex> lk(_mouseQMutex);
            if (_pendingLight) {
                live = std::exchange(_pendingLight, std::nullopt);
                generation = _lightGeneration.load();
                due = 0;
            } else if (_wakeLightDue.exchange(false) && live) {
                due = 0;
            }
            if (!_mouseQ.empty()) {
                task = std::move(_mouseQ.front());
                _mouseQ.pop();
            } else if (_mouseRefreshPending.exchange(false)) {
                doRefresh = true;
                force = _mouseForceRescan.exchange(false);
            }
        }

        if (WaitForSingleObject(_stopEvent.Get(), 0) == WAIT_OBJECT_0) break;
        if (!task && !doRefresh) {
            const bool dispOn = _displayOn.load();
            const auto now = GetTickCount64();
            if (live && now >= due && dispOn) {
                const auto wait = _keyboard.PumpLighting(*live, {&_lightGeneration, generation}, _displayOn.load());
                due = wait == INFINITE ? UINT64_MAX : GetTickCount64() + wait;
                _livePumping.store(due != UINT64_MAX, std::memory_order_relaxed);
                continue;
            }
            _livePumping.store(live && due != UINT64_MAX && dispOn, std::memory_order_relaxed);
            const DWORD timeout = live && due != UINT64_MAX && dispOn
                                    ? static_cast<DWORD>(due > now ? due - now : 0) : INFINITE;
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeout);
            if (w == WAIT_OBJECT_0) break;
            if (!_displayOn.load()) _keyboard.ReleaseLiveSession();
            continue;
        }

        if (task) {
            task();
        }
        if (doRefresh) {
            MouseSnapshot snap = _mouse.ReadSnapshot(force);
            _shm.WriteMouse(snap);
            KeyboardSnapshot kb = _keyboard.ReadSnapshot(force, !force);
            const bool kbBusy = (kb.lastError == "键盘总线忙");
            if (live && !kbBusy) due = 0;
            if (!kbBusy) _shm.WriteKeyboard(kb);
            {
                std::lock_guard<std::mutex> lk(_latestMouseLock);
                _pendingMouseSnap = std::move(snap);
                if (!kbBusy) {
                    _pendingKbSnap = std::move(kb);
                    _hasPendingKbSnap = true;
                }
            }
            if (_hwnd) PostMessageW(_hwnd, WM_APP_MOUSE_POLL_DONE, 0, 0);
        }
    }
    _keyboard.ReleaseLiveSession();
}

DWORD WINAPI TrayDaemon::MouseWorkerThunk(LPVOID param) {
    if (auto* self = reinterpret_cast<TrayDaemon*>(param))
        self->MouseWorkerLoop();
    return 0;
}

void TrayDaemon::OnPowerResume() {
    if (_hwnd) SetTimer(_hwnd, kTimerPowerResume, 2200, nullptr);
}

LRESULT TrayDaemon::HandleMessage(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == _msgTaskbarCreated && _msgTaskbarCreated != 0) {
        _lastIconSig = UINT64_MAX;
        _lastTipText.clear();
        AddTrayIcon();
        UpdateTrayIconAndTip(false);
        return 0;
    }

    switch (msg) {
        case WM_APP_TRAY: {
            const UINT ev = LOWORD(lp);
            if (ev == WM_LBUTTONUP) {
                ToggleOrOpenPanel(false);
            } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                ShowContextMenu();
            }
            return 0;
        }

        case WM_APP_MOUSE_POLL_DONE: {
            {
                std::lock_guard<std::mutex> lk(_latestMouseLock);
                _lastMouse = std::move(_pendingMouseSnap);
                if (_hasPendingKbSnap) {
                    _lastKeyboard = std::move(_pendingKbSnap);
                    _hasPendingKbSnap = false;
                }
            }
            UpdateTrayIconAndTip(true);
            if (!_livePumping.load(std::memory_order_relaxed)) TrimProcessMemory();
            return 0;
        }

        case WM_APP_SYNC_FROM_PANEL: {
            if (!wp) {
                AppConfig loaded = AppConfig::Load();
                if (!loaded.loadFailed) _config = std::move(loaded);
                if (_hwnd && _config.mousePollIntervalSeconds != _activeMousePollSec) {
                    _activeMousePollSec = _config.mousePollIntervalSeconds;
                    SetTimer(_hwnd, kTimerMousePoll, (UINT)(_activeMousePollSec * 1000), nullptr);
                }
            }
            const bool wasKbConnected = _lastKeyboard.connected;
            SharedSnapshotShm copy{};
            if (_shm.ReadCopy(copy)) {
                SnapshotShmClient::DecodeMouse(copy, _lastMouse);
                SnapshotShmClient::DecodeKeyboard(copy, _lastKeyboard);
                _keyboard.SyncPanelSnapshot(_lastKeyboard);
                if (!wasKbConnected && _lastKeyboard.connected && _mouseQSignal.Valid()) {
                    _wakeLightDue.store(true);
                    SetEvent(_mouseQSignal.Get());
                }
            }
            UpdateTrayIconAndTip(true);
            if (!_livePumping.load(std::memory_order_relaxed)) TrimProcessMemory();
            return 0;
        }

        case WM_APP_KB_LIVE: {
            // This message is accepted from a non-elevated panel. It can
            // only display a bounded lighting scene. It cannot persist one.
            b87::Scene scene;
            if (!b87::Unpack(wp, lp, scene) || !_mouseQSignal.Valid()) return 0;
            if (!b87::IsDarkIdle(scene.effect)) ByKeyboardClient::ReserveEpoch();
            {
                std::lock_guard<std::mutex> lk(_mouseQMutex);
                _pendingLight = scene;
                ++_lightGeneration;
            }
            SetEvent(_mouseQSignal.Get());
            return 0;
        }

        case WM_APP_COMMIT_KB_LIGHT: {
            const auto epoch = static_cast<uint32_t>(wp);
            if (!epoch || !_mouseQSignal.Valid()) return 0;
            AppConfig loaded = AppConfig::Load();
            if (loaded.loadFailed) return 0;
            _config = std::move(loaded);
            const auto light = ByKeyboardClient::Lighting::FromRequest(LightingRequest::FromConfig(_config, false));
            if (!b87::IsDarkIdle(light.Preview().effect)) return 0;
            {
                std::lock_guard<std::mutex> lk(_mouseQMutex);
                _pendingLight = light.Preview();
                ++_lightGeneration;
                _mouseQ.push([this, epoch, light]() {
                    std::string err;
                    if (_keyboard.ApplyLighting(light, false, err, {}, epoch)) {
                        KeyboardSnapshot kb;
                        if (_keyboard.LastKnownSnapshot(kb)) {
                            _shm.WriteKeyboard(kb);
                            if (_hwnd) PostMessageW(_hwnd, WM_APP_SYNC_FROM_PANEL, 1, 0);
                        }
                    }
                });
            }
            SetEvent(_mouseQSignal.Get());
            UpdateTrayIconAndTip(false);
            return 0;
        }

        case WM_APP_RESTART_ELEVATED: {
            std::wstring exe = GetExePath();
            wchar_t args[96];
            std::swprintf(args, 96, L"--elevated --wait-pid %lu", (unsigned long)GetCurrentProcessId());
            if ((INT_PTR)ShellExecuteW(nullptr, L"runas", exe.c_str(), args, nullptr, SW_SHOWNORMAL) > 32) {
                PostMessageW(_hwnd, WM_APP_EXIT_DAEMON, 0, 0);
            }
            return 0;
        }

        case WM_APP_EXIT_DAEMON:
            ShutdownGracefully();
            PostQuitMessage(0);
            return 0;

        case WM_TIMER:
            if (wp == kTimerMousePoll) {
                SharedSnapshotShm cur = {};
                HWND panelHwnd = _shm.ReadCopy(cur) ? reinterpret_cast<HWND>((uintptr_t)cur.panelHwnd) : nullptr;
                if (!IsPanelWindow(panelHwnd)) {
                    EnqueueMouseRefresh(false);
                }
            } else if (wp == kTimerPowerResume) {
                KillTimer(_hwnd, kTimerPowerResume);
                EnqueueMouseRefresh(true);
                SpawnOneShotHelper(_config.applyOnStartup ? L"--apply-saved" : L"--refresh-mb", false);
            }
            return 0;

        case WM_DISPLAYCHANGE:
            _lastIconSig = UINT64_MAX;
            _lightTaskbar = IsWindowsLightTheme(L"SystemUsesLightTheme");
            UpdateTrayIconAndTip(false);
            return 0;
        case WM_THEMECHANGED:
        case WM_SETTINGCHANGE: {
            if (msg == WM_SETTINGCHANGE && lp != 0 &&
                _wcsicmp(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet") != 0 &&
                _wcsicmp(reinterpret_cast<LPCWSTR>(lp), L"WindowMetrics") != 0) {
                return 0;
            }
            const bool nextLight = IsWindowsLightTheme(L"SystemUsesLightTheme");
            const uint64_t nextSig = BatteryIconKey(_lastMouse, _config.lowBatteryThreshold, nextLight,
                                                    theme::Lights::FromConfig(_config));
            if (nextLight != _lightTaskbar || nextSig != _lastIconSig) {
                _lightTaskbar = nextLight;
                UpdateTrayIconAndTip(false);
                if (!_livePumping.load(std::memory_order_relaxed)) TrimProcessMemory();
            }
            return 0;
        }

        case WM_POWERBROADCAST:
            if (wp == PBT_POWERSETTINGCHANGE && lp) {
                const auto* info = reinterpret_cast<const POWERBROADCAST_SETTING*>(lp);
                if (IsEqualGUID(info->PowerSetting, kDisplayStatus) && info->DataLength == sizeof(DWORD)) {
                    const bool nowOn = info->Data[0] != 0;
                    const bool wasOn = _displayOn.exchange(nowOn);
                    if (!wasOn && nowOn) _wakeLightDue.store(true);
                    if (_mouseQSignal.Valid()) SetEvent(_mouseQSignal.Get());
                }
            }
            if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)
                OnPowerResume();
            return TRUE;

        case WM_QUERYENDSESSION:
            return TRUE;

        case WM_ENDSESSION:
            if (wp) ShutdownGracefully();
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void TrayDaemon::ShutdownGracefully() {
    if (!_stopEvent.Valid()) return;
    if (WaitForSingleObject(_stopEvent.Get(), 0) == WAIT_OBJECT_0) return;
    ++_lightGeneration;
    SetEvent(_stopEvent.Get());
    if (_displayNotify) {
        UnregisterPowerSettingNotification(_displayNotify);
        _displayNotify = nullptr;
    }

    if (_hwnd) {
        KillTimer(_hwnd, kTimerMousePoll);
        KillTimer(_hwnd, kTimerPowerResume);
    }

    // Close ephemeral panel if open
    SharedSnapshotShm cur = {};
    if (_shm.ReadCopy(cur)) {
        HWND panelHwnd = reinterpret_cast<HWND>((uintptr_t)cur.panelHwnd);
        if (IsPanelWindow(panelHwnd)) {
            SendMessageTimeoutW(panelHwnd, WM_APP_CLOSE_PANEL, 0, 0, SMTO_ABORTIFHUNG, 500, nullptr);
        }
        // Restore safe autonomous fan curves on exit if any manual channel override was applied
        if (cur.fanManualOverrideActive && _isAdmin) {
            SpawnOneShotHelper(L"--restore-safe", true, 3000);
        }
    }

    if (_mouseWorkerThread.Valid()) {
        WaitForSingleObject(_mouseWorkerThread.Get(), INFINITE);
        _mouseWorkerThread.Reset();
    }

    if (_hwnd) {
        NOTIFYICONDATAW nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = _hwnd;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        DestroyWindow(_hwnd);
        _hwnd = nullptr;
    }
    if (_trayHicon) { DestroyIcon(_trayHicon); _trayHicon = nullptr; }
    _shm.Close();
}

int TrayDaemon::Run() {
    _config = AppConfig::Load();
    _isAdmin = IsAdministrator();
    if (!_shm.OpenOrCreate(true)) return 1;

    _msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProcThunk;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CheCore_Daemon_Wnd";
    RegisterClassExW(&wc);

    // Top-level invisible window (NOT HWND_MESSAGE, so WM_SETTINGCHANGE / WM_POWERBROADCAST / TaskbarCreated arrive!)
    _hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"CheCore", WS_POPUP,
                            0, 0, 0, 0, nullptr, nullptr, wc.hInstance, this);
    if (!_hwnd) return 1;

    // Allow Medium-IL Explorer / panel helpers to deliver tray & sync messages to an elevated daemon.
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        using ChangeFilterFn = BOOL(WINAPI*)(HWND, UINT, DWORD, PCHANGEFILTERSTRUCT);
        auto pFilter = reinterpret_cast<ChangeFilterFn>(
            reinterpret_cast<void*>(GetProcAddress(u32, "ChangeWindowMessageFilterEx")));
        if (pFilter) {
            constexpr DWORD kAllow = 1; // MSGFLT_ALLOW
            pFilter(_hwnd, WM_APP_TRAY, kAllow, nullptr);
            pFilter(_hwnd, WM_APP_SYNC_FROM_PANEL, kAllow, nullptr);
            pFilter(_hwnd, WM_APP_COMMIT_KB_LIGHT, kAllow, nullptr);
            pFilter(_hwnd, WM_APP_KB_LIVE, kAllow, nullptr);
            if (_msgTaskbarCreated != 0) pFilter(_hwnd, _msgTaskbarCreated, kAllow, nullptr);
        }
    }

    _shm.SetDaemon(_hwnd, _isAdmin);
    _displayNotify = RegisterPowerSettingNotification(_hwnd, &kDisplayStatus, DEVICE_NOTIFY_WINDOW_HANDLE);

    _stopEvent.Reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    _mouseQSignal.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    _showEvent.Reset(CreateEventW(nullptr, FALSE, FALSE, kShowFlyoutEvent));

    if (!_stopEvent.Valid() || !_mouseQSignal.Valid()) return 1;
    AddTrayIcon();

    _mouseWorkerThread.Reset(CreateThread(
        nullptr, 256 * 1024, &TrayDaemon::MouseWorkerThunk, this,
        STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));

    if (!_mouseWorkerThread.Valid()) return 1;
    // Initial lightweight mouse probe + one-time background auto-start cache + optional boot profile apply
    EnqueueMouseRefresh(true);
    {
        std::lock_guard<std::mutex> lk(_mouseQMutex);
        _mouseQ.push([this]() {
            bool en = IsAutoStartEnabled();
            _shm.SetAutoStartState(en);
        });
    }
    SetEvent(_mouseQSignal.Get());
    if (_applySavedOnBoot && _config.applyOnStartup) {
        SpawnOneShotHelper(L"--apply-saved", false);
    } else if (_config.applyOnStartup) {
        // A manual tray restart should also resume a saved live colour,
        // without reapplying fans or writing any nonvolatile keyboard settings.
        const auto scene = ByKeyboardClient::Lighting::FromRequest(LightingRequest::FromConfig(_config, false)).Preview();
        if (!b87::IsDarkIdle(scene.effect)) PostMessageW(_hwnd, WM_APP_KB_LIVE, b87::Pack(scene), scene.speed);
    }

    _activeMousePollSec = _config.mousePollIntervalSeconds;
    SetTimer(_hwnd, kTimerMousePoll, (UINT)(_activeMousePollSec * 1000), nullptr);
    TrimProcessMemory();

    // Zero-extra-thread message loop: multiplexes Win32 messages & cross-instance _showEvent directly
    HANDLE showH = _showEvent.Get();
    bool running = true;
    while (running) {
        DWORD waitCount = showH ? 1 : 0;
        DWORD w = MsgWaitForMultipleObjects(waitCount, waitCount ? &showH : nullptr, FALSE, INFINITE, QS_ALLINPUT);
        if (w == WAIT_FAILED) break;
        if (waitCount && w == WAIT_OBJECT_0) {
            ToggleOrOpenPanel(true);
        }
        MSG msg = {};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    ShutdownGracefully();
    return 0;
}

} // namespace checore
