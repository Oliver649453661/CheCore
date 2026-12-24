#include "panel/app.hpp"
#include <windowsx.h>
#include <cmath>

namespace checore {
using namespace panel;

void D2dPanelApp::ClosePanel(bool lostFocus) {
    if (_closing || !_hwnd) return;
    if (_draggingSlider != CID_NONE) CancelDrag();
    _closing = true;
    _shm.SetPanelClosedTick(lostFocus ? GetTickCount64() : 0);
    DestroyWindow(_hwnd);
}

LRESULT CALLBACK D2dPanelApp::WndProcThunk(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    D2dPanelApp* self = reinterpret_cast<D2dPanelApp*>(GetWindowLongPtrW(hw, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = reinterpret_cast<D2dPanelApp*>(cs->lpCreateParams);
        if (self) self->_hwnd = hw;
        SetWindowLongPtrW(hw, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self) return self->HandleMessage(hw, msg, wp, lp);
    return DefWindowProcW(hw, msg, wp, lp);
}

LRESULT D2dPanelApp::HandleMessage(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE: {
        if (!_openedTick || _closing) break;
        bool needPaint = false;
        if (msg == WM_DPICHANGED) {
            _dpi = std::max(96.0f, float(HIWORD(wp)));
            ReleaseSurface();
            needPaint = true;
        }
        MONITORINFO mon{};
        mon.cbSize = sizeof(mon);
        if (GetMonitorInfoW(MonitorFromWindow(hw, MONITOR_DEFAULTTONEAREST), &mon) &&
            !EqualRect(&_workAreaPx, &mon.rcWork)) {
            _workAreaPx = mon.rcWork;
            needPaint = true;
        }
        if (msg == WM_SETTINGCHANGE) {
            BOOL anim = TRUE;
            if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0))
                _animateSelection = anim != FALSE;
            if (_config.theme == "auto") {
                const bool nextDark = _config.ResolveIsDarkTheme();
                if (nextDark != _isDark) {
                    _isDark = nextDark;
                    if (_useDwmAcrylic) ApplyDwmBackdrop();
                    needPaint = true;
                }
            }
        }
        if (needPaint) RequestPaint();
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC hdc = BeginPaint(hw, &ps);
        const RECT surface{0, 0, _surfPxW, _surfPxH};
        RECT paint{};
        if (_useDwmAcrylic && _frameValid && IntersectRect(&paint, &ps.rcPaint, &surface)) {
            BitBlt(hdc, paint.left, paint.top, paint.right - paint.left, paint.bottom - paint.top, _dibDc,
                   paint.left, paint.top, SRCCOPY);
            GdiFlush();
        }
        EndPaint(hw, &ps);
        return 0;
    }

    case WM_APP_UI_CALLBACK:
        DrainUiCallbacks();
        return 0;

    case WM_APP_PAINT_PANEL:
        if (_paintQueued) LayoutAndPaint(true);
        return 0;

    case WM_APP_RELOAD_LIGHTING:
        ReloadLighting();
        return 0;

    case WM_APP_CLOSE_PANEL:
        ClosePanel();
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && !_closing && (GetTickCount64() - _openedTick) > 150) {
            ClosePanel(true);
        }
        return 0;

    case WM_MOUSEMOVE: {
        float dx = GET_X_LPARAM(lp) * 96.0f / _dpi;
        float dy = GET_Y_LPARAM(lp) * 96.0f / _dpi;
        if (_draggingSlider != CID_NONE) {
            UpdateSliderFromMouse(dx, false);
            return 0;
        }
        HitRect hr;
        ControlId nid = HitTest(dx, dy, &hr);
        if (nid != _hoverId) {
            const ControlId previousHover = _hoverId;
            const bool hadTooltip = _tooltipShown;
            _hoverId = nid;
            _tooltipShown = false;
            KillTimer(_hwnd, kTimerHoverTip);
            if (nid != CID_NONE && (!hr.tooltip.empty() || (nid == CID_STATUS && _footerStatus.size() > 20)))
                SetTimer(_hwnd, kTimerHoverTip, 450, nullptr);
            if (hadTooltip)
                RequestPaint();
            else
                PaintControls(previousHover, nid);
        }
        if (!_trackingMouse) {
            TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, _hwnd, 0};
            _trackingMouse = TrackMouseEvent(&tme) != FALSE;
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        _trackingMouse = false;
        if (_hoverId != CID_NONE || _tooltipShown) {
            const ControlId previousHover = _hoverId;
            const bool hadTooltip = _tooltipShown;
            _hoverId = CID_NONE;
            _tooltipShown = false;
            KillTimer(_hwnd, kTimerHoverTip);
            if (hadTooltip)
                RequestPaint();
            else
                PaintControls(previousHover);
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            const auto* hit = Hit(_hoverId);
            if (hit && !hit->enabled)
                SetCursor(_curArrow);
            else if (_hoverId == CID_LIGHT_HEX_INPUT || _hoverId == CID_DPI_CUSTOM_INPUT)
                SetCursor(_curIbeam ? _curIbeam : LoadCursorW(nullptr, IDC_IBEAM));
            else if (_hoverId != CID_NONE)
                SetCursor(_curHand ? _curHand : LoadCursorW(nullptr, IDC_HAND));
            else
                SetCursor(_curArrow ? _curArrow : LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_LBUTTONDOWN: {
        float dx = GET_X_LPARAM(lp) * 96.0f / _dpi;
        float dy = GET_Y_LPARAM(lp) * 96.0f / _dpi;
        HitRect hr;
        ControlId id = HitTest(dx, dy, &hr);
        const bool hadTooltip = _tooltipShown;
        _tooltipShown = false;
        KillTimer(_hwnd, kTimerHoverTip);
        if (id != CID_NONE && hr.enabled) {
            _pressedId = id;
            if (_keyFocus != CID_NONE) {
                auto old = _keyFocus;
                _keyFocus = CID_NONE;
                PaintControls(old);
            }
            SetCapture(_hwnd);
            bool isSlider = IsSlider(id);
            if (isSlider) {
                if (_focusedInput != CID_NONE || hadTooltip) {
                    _focusedInput = CID_NONE;
                    RequestPaint();
                }
                _draggingSlider = id;
                _sliderAnimId = id;
                _dragTrackX = hr.x;
                _dragTrackW = hr.w;
                if (id == CID_DPI_SLIDER) _dpiBeforeDrag = _pendingDpi;
                if (!UpdateSliderFromMouse(dx, false)) PaintControls(id);
            } else if (hadTooltip) {
                RequestPaint();
            } else {
                PaintControls(id);
            }
        } else if (_focusedInput != CID_NONE || hadTooltip) {
            _focusedInput = CID_NONE;
            RequestPaint();
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        float dx = GET_X_LPARAM(lp) * 96.0f / _dpi;
        float dy = GET_Y_LPARAM(lp) * 96.0f / _dpi;
        const ControlId wasPressed = _pressedId;
        _pressedId = CID_NONE;
        if (_draggingSlider != CID_NONE) {
            auto slider = _draggingSlider;
            UpdateSliderFromMouse(dx, true);
            _draggingSlider = CID_NONE;
            if (GetCapture() == _hwnd) ReleaseCapture();
            if (slider == CID_DPI_SLIDER)
                RepaintViewport(137, kPresetY + 38 + (_dpiFineTuneOpen ? kFineH : 0));
            else if (slider == CID_LIGHT_BRI_SLIDER || slider == CID_RAM_BRI_SLIDER ||
                     slider == CID_KB_BRI_SLIDER || slider == CID_LIGHT_KB_BRI_SLIDER)
                RequestPaint();
            else if (slider >= CID_FAN_CURVE_START_PCT && slider <= CID_FAN_CURVE_FULL_TEMP)
                RepaintViewport(FanDrawerY() + 38, FanDrawerY() + 164);
            else
                PaintControlRow(slider);
            return 0;
        }
        if (GetCapture() == _hwnd) ReleaseCapture();
        HitRect hr;
        ControlId upId = HitTest(dx, dy, &hr);
        if (wasPressed != CID_NONE && upId == wasPressed && hr.enabled) {
            HandleClick(upId);
        } else {
            PaintControls(wasPressed);
        }
        return 0;
    }

    case WM_CAPTURECHANGED:
        if (_pressedId != CID_NONE || _draggingSlider != CID_NONE) CancelDrag();
        return 0;

    case WM_MOUSEWHEEL: {
        if (_draggingSlider != CID_NONE || _layout.MaxScroll() == 0) return 0;
        // Retain sub-pixel motion from precision touchpads.
        _wheelRemainder += GET_WHEEL_DELTA_WPARAM(wp) * 34;
        int dy = _wheelRemainder / WHEEL_DELTA;
        _wheelRemainder %= WHEEL_DELTA;
        const float scroll = ClampF(_scrollOffset - dy, 0, _layout.MaxScroll());
        if (scroll != _scrollOffset) {
            KillTimer(hw, kTimerHoverTip);
            if (!TryFastScroll(_scrollOffset, scroll, true)) {
                _tooltipShown = false;
                _scrollOffset = scroll;
                _hoverId = CID_NONE;
                RequestPaint();
            }
        }
        return 0;
    }

    case WM_KEYDOWN:
        HandleKeyDown(wp);
        return 0;

    case WM_CHAR:
        HandleChar((wchar_t)wp);
        return 0;

    case WM_TIMER: {
        if (wp == kTimerAnim) {
            if (_selectionAnimating && !_paintQueued) {
                const RECT area = _selectionArea;
                if (!LayoutAndPaint(true, &area, true)) RequestPaint();
            }
            return 0;
        }
        if (wp == kTimerMbPoll) {
            _mbRefreshPending = true;
            SetEvent(_mbQSignal.Get());
            return 0;
        }
        if (wp == kTimerMousePoll) {
            if (_page == Page::Keyboard) {
                if (!_snap.keyboard.connected || _snap.keyboard.isBluetooth) {
                    _kbRefreshPending = true;
                    SetEvent(_mouseQSignal.Get());
                } else if (_snap.keyboard.isWired) {
                    _kbWiredCheckPending = true;
                    SetEvent(_mouseQSignal.Get());
                }
            } else {
                _mouseRefreshPending = true;
                SetEvent(_mouseQSignal.Get());
            }
            return 0;
        }
        if (wp == kTimerCaret) {
            if (_focusedInput != CID_NONE && !_replaceInput) {
                _caretVisible = !_caretVisible;
                if (!ToggleCaretDirectPixels(true)) PaintControls(_focusedInput);
            } else if (_focusedInput == CID_NONE) {
                KillTimer(_hwnd, kTimerCaret);
            }
            return 0;
        }
        if (wp == kTimerHoverTip) {
            KillTimer(_hwnd, kTimerHoverTip);
            if (_hoverId != CID_NONE) {
                _tooltipShown = true;
                RequestPaint();
            }
            return 0;
        }
        if (wp == kTimerKbCommit) {
            FlushPendingKbCommit();
            return 0;
        }
        if (wp == kTimerIdleTrim) {
            KillTimer(_hwnd, kTimerIdleTrim);
            if (!_selectionAnimating && _draggingSlider == CID_NONE && !_closing) {
                ReleaseRenderTargetOnly();
                TrimProcessMemory();
            }
            return 0;
        }
        if (wp == kTimerDeepHibernate) {
            KillTimer(_hwnd, kTimerDeepHibernate);
            if (!_selectionAnimating && _draggingSlider == CID_NONE && !_closing) {
                HibernateGraphics();
            }
            return 0;
        }
        break;
    }

    case WM_DESTROY: {
        KillTimer(hw, kTimerAnim);
        KillTimer(hw, kTimerMbPoll);
        KillTimer(hw, kTimerMousePoll);
        KillTimer(hw, kTimerCaret);
        KillTimer(hw, kTimerHoverTip);
        KillTimer(hw, kTimerIdleTrim);
        KillTimer(hw, kTimerDeepHibernate);
        KillTimer(hw, kTimerKbCommit);
        {
            std::lock_guard<std::mutex> lk(_uiSyncLock);
            _hwnd = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

int D2dPanelApp::RunInteractive() {
    UniqueHandle panelMtx(CreateMutexW(nullptr, TRUE, L"Local\\CheCore_Panel_Mutex"));
    if (!panelMtx.Valid()) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    _offscreenMode = false;
    BOOL animateSelection = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animateSelection, 0)) {
        _animateSelection = animateSelection != FALSE;
    }
    _shm.OpenOrCreate(false);
    if (!_shm.ReadIntoSnapshot(_snap)) _snap.isAdmin = IsAdministrator();
    {
        const bool kbOn = _config.lightsEnabled && _config.kbEnabled;
        const std::string& fbHex = _config.syncKbWithMotherboard ? _config.mbColorHex : _config.kbColorHex;
        const int fbBri = kbOn ? (_config.syncKbWithMotherboard ? _config.mbBrightness : _config.kbBrightness) : 0;
        const std::string& fbMode = _config.syncKbWithMotherboard ? _config.mbMode : _config.kbMode;
        _hub.SeedKeyboardSnapshot(_snap.keyboard, fbHex, fbBri, fbMode);
    }
    bool autoStartCached = false;
    {
        SharedSnapshotShm cur = {};
        if (_shm.ReadCopy(cur) && cur.autoStartState != 0) {
            _autoStartChecked = (cur.autoStartState == 2);
            autoStartCached = true;
        }
    }
    SyncLiveSlidersFromState();

    // Resolve monitor working area & native DPI at anchor point
    POINT anchor = {_anchorX, _anchorY};
    if (anchor.x == 0 && anchor.y == 0) GetCursorPos(&anchor);
    HMONITOR hMon = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hMon, &mi))
        _workAreaPx = mi.rcWork;
    else
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &_workAreaPx, 0);

    HDC sc = GetDC(nullptr);
    _dpi = (float)GetDeviceCaps(sc, LOGPIXELSX);
    ReleaseDC(nullptr, sc);
    if (_dpi < 96.0f) _dpi = 96.0f;

    if (!InitGraphics()) return 1;

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProcThunk;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"CheCore_D2D_Panel";
    RegisterClassExW(&wc);

    // Try native Windows 11 DWM Acrylic (DWMSBT_TRANSIENTWINDOW) first for real-time frosted desktop blur;
    // gracefully fall back to WS_EX_LAYERED on legacy OS builds.
    _hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"CheCore", WS_POPUP,
                            _workAreaPx.right - 100, _workAreaPx.bottom - 100, 100, 100, nullptr, nullptr,
                            wc.hInstance, this);
    if (!_hwnd) return 1;

    _useDwmAcrylic = ApplyDwmBackdrop();
    if (!_useDwmAcrylic) {
        SetWindowLongPtrW(_hwnd, GWL_EXSTYLE, WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW);
    }

    // Query exact per-monitor DPI via GetDpiForWindow if available on Win10/11
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        auto pGetDpi =
            reinterpret_cast<UINT(WINAPI*)(HWND)>(reinterpret_cast<void*>(GetProcAddress(u32, "GetDpiForWindow")));
        if (pGetDpi) {
            UINT d = pGetDpi(_hwnd);
            if (d >= 96) _dpi = (float)d;
        }
    }

    // Present a readable frame from the shared snapshot before starting hardware reads.
    if (!LayoutAndPaint(true)) {
        ClosePanel();
        return 1;
    }
    _shm.SetPanel(_hwnd);
    _openedTick = GetTickCount64();
    ShowWindow(_hwnd, SW_SHOW);
    UpdateWindow(_hwnd);
    SetForegroundWindow(_hwnd);

    // Mouse is the initial page. Keyboard state hydrates from shared memory on open
    // without touching USB HID (wired Feature reads cause a visible LED blink on B87).
    if (!StartWorkers()) {
        _shm.SetPanel(nullptr);
        ClosePanel();
        return 1;
    }
    _mouseRefreshPending = true;
    SetEvent(_mouseQSignal.Get());

    if (!autoStartCached) {
        std::lock_guard<std::mutex> lk(_mbQMutex);
        _mbQ.push([this]() {
            if (_closing) return;
            bool en = IsAutoStartEnabled();
            _shm.SetAutoStartState(en);
            PostUi([this, en]() {
                if (_autoStartChecked != en) {
                    _autoStartChecked = en;
                    RepaintFooter();
                }
            });
        });
        SetEvent(_mbQSignal.Get());
    }

    SetTimer(_hwnd, kTimerMousePoll, 15000, nullptr);
    SetTimer(_hwnd, kTimerIdleTrim, 1500, nullptr);
    SetTimer(_hwnd, kTimerDeepHibernate, 30000, nullptr);

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    _shm.SetPanel(nullptr);

    // Free the renderer at dismissal and let queued hardware writes and saves finish.
    ShutdownGraphics();
    StopAndDrainWorkers();
    DrainUiCallbacks();
    if (_pendingConfig) {
        std::string error;
        if (!_pendingConfig->Save(error)) OutputDebugStringA(error.c_str());
        _pendingConfig.reset();
    }
    // A queued save and final RAM frame must complete before the tray reads
    // the final choice. The flyout is already hidden at this point.
    HandOffKbCommitToDaemon();
    NotifyDaemonSync(true);

    // Forward Quit / Elevate requests cleanly to resident daemon
    SharedSnapshotShm cur = {};
    if (_shm.ReadCopy(cur)) {
        HWND dh = reinterpret_cast<HWND>((uintptr_t)cur.daemonHwnd);
        if (dh && IsWindow(dh)) {
            if (_closeRequestedByExit)
                PostMessageW(dh, WM_APP_EXIT_DAEMON, 0, 0);
            else if (_closeRequestedByElevate)
                PostMessageW(dh, WM_APP_RESTART_ELEVATED, 0, 0);
        }
    }
    return 0;
}

} // namespace checore
