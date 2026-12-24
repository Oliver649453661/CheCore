#pragma once

#include "core/types.hpp"
#include "hardware/by_keyboard.hpp"
#include "hardware/hidpp_mouse.hpp"
#include "core/util.hpp"
#include <windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>

namespace checore {

// Ultra-lightweight (<1 MB Working Set) pure-Win32 resident tray daemon.
// Displays the mouse battery icon in the system tray,
// polls Logitech HID++ 2.0 battery periodically, and spawns the ephemeral
// Direct2D+DirectWrite flyout (--panel) on demand using a shared snapshot.
class TrayDaemon {
public:
    explicit TrayDaemon(bool applySavedOnBoot);
    ~TrayDaemon();
    int Run();

private:
    bool _applySavedOnBoot = false;
    AppConfig _config;
    HidppClient _mouse;
    ByKeyboardClient _keyboard;
    SnapshotShmClient _shm;
    MouseSnapshot _lastMouse;
    KeyboardSnapshot _lastKeyboard;
    bool _lightTaskbar = false;
    bool _lowBatteryNotified = false;
    bool _kbLowBatteryNotified = false;
    bool _isAdmin = false;

    HWND _hwnd = nullptr;
    HICON _trayHicon = nullptr;
    uint64_t _lastIconSig = UINT64_MAX;
    std::wstring _lastTipText;
    UINT _msgTaskbarCreated = 0;

    UniqueHandle _showEvent;
    UniqueHandle _stopEvent;
    UniqueHandle _panelProcess;

    // Single lightweight Win32 mouse worker (64 KB stack; zero WMI/COM/D2D ever loaded in daemon)
    std::mutex _mouseQMutex;
    std::queue<std::function<void()>> _mouseQ;
    UniqueHandle _mouseQSignal;
    std::atomic<bool> _mouseRefreshPending{ false };
    std::atomic<bool> _mouseForceRescan{ false };
    UniqueHandle _mouseWorkerThread;
    std::optional<b87::Scene> _pendingLight;
    std::atomic<uint64_t> _lightGeneration{0};
    std::atomic<bool> _displayOn{true};
    std::atomic<bool> _wakeLightDue{false};
    std::atomic<bool> _livePumping{false};
    int _activeMousePollSec = 45;
    HPOWERNOTIFY _displayNotify = nullptr;
    std::mutex _latestMouseLock;
    MouseSnapshot _pendingMouseSnap;
    KeyboardSnapshot _pendingKbSnap;
    bool _hasPendingKbSnap = false;

    static LRESULT CALLBACK WndProcThunk(HWND hw, UINT msg, WPARAM wp, LPARAM lp);
    static DWORD WINAPI MouseWorkerThunk(LPVOID param);
    LRESULT HandleMessage(HWND hw, UINT msg, WPARAM wp, LPARAM lp);

    void AddTrayIcon();
    void UpdateTrayIconAndTip(bool checkLowBattery);
    void ShowContextMenu();
    void ToggleOrOpenPanel(bool forceOpen);
    DWORD SpawnOneShotHelper(const std::wstring& args, bool waitForExit, DWORD waitMs = 4000,
                             UniqueHandle* process = nullptr);
    void EnqueueMouseRefresh(bool forceRescan);
    void MouseWorkerLoop();
    void OnPowerResume();
    void ShutdownGracefully();
};

} // namespace checore
