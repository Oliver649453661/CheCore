#include "panel/app.hpp"
#include <windowsx.h>
#include <cmath>

namespace checore {
using namespace panel;

void D2dPanelApp::SelectPage(Page page) {
    if (_draggingSlider != CID_NONE || _page == page) return;
    _page = page;
    if (!_refreshMouse && !_refreshKeyboard && !_refreshBoard && !_autoStartBusy) {
        _footerStatus.clear();
        _footerTone = 0;
    }
    _scrollOffset = 0;
    _reveal = _focusedInput = _keyFocus = _hoverId = CID_NONE;
    _tooltipShown = _confirmFlashVisible = _confirmLightVisible = false;
    if (_hwnd) {
        KillTimer(_hwnd, kTimerHoverTip);
        KillTimer(_hwnd, kTimerCaret);
        // No fan telemetry is displayed on the mouse, keyboard, or lighting pages.
        KillTimer(_hwnd, kTimerMbPoll);
        if (!_demo && (page == Page::Cooling || page == Page::Lighting)) {
            _mbRefreshPending = true;
            SetEvent(_mbQSignal.Get());
            SetTimer(_hwnd, kTimerMbPoll, page == Page::Cooling ? UINT(_config.pollIntervalSeconds * 1000) : 15000,
                     nullptr);
        }
        if (!_demo && (page == Page::Keyboard || page == Page::Lighting)) {
            bool needKbPoll = !_snap.keyboard.connected || _snap.keyboard.isBluetooth;
            if (!needKbPoll && _snap.keyboard.isWired && !ByKeyboardClient::IsWiredDevicePresent()) {
                needKbPoll = true;
                _kbForceRescan = true;
            }
            if (needKbPoll) {
                _kbRefreshPending = true;
                SetEvent(_mouseQSignal.Get());
            }
        }
    }
    RequestPaint();
}

D2dPanelApp::ControlId D2dPanelApp::HitTest(float dx, float dy, HitRect* out) const {
    for (auto it = _hits.rbegin(); it != _hits.rend(); ++it) {
        const auto& h = *it;
        if (h.inScrollArea && (dy < _layout.ViewTop() || dy >= _layout.FooterY())) continue;
        if (dx >= h.x && dx < h.x + h.w && dy >= h.y && dy < h.y + h.h) {
            if (out) *out = h;
            return h.id;
        }
    }
    return CID_NONE;
}

bool D2dPanelApp::IsSlider(ControlId id) {
    return id == CID_LIGHT_BRI_SLIDER || id == CID_LIGHT_SPD_SLIDER || id == CID_RAM_BRI_SLIDER ||
           id == CID_LIGHT_KB_BRI_SLIDER || id == CID_KB_BRI_SLIDER || id == CID_KB_SPD_SLIDER ||
           id == CID_DPI_SLIDER || (id >= CID_FAN_MANUAL_SLIDER && id <= CID_FAN_CURVE_FULL_TEMP);
}

void D2dPanelApp::SetMasterLighting(bool on) {
    _config.SetLightsEnabled(on, _lastLitBrightness);
    _liveBri = _config.mbBrightness;
    if (_liveBri > 0) _lastLitBrightness = _liveBri;
}

void D2dPanelApp::DetachKeyboardFromSync() {
    if (!_config.syncKbWithMotherboard) return;
    _config.syncKbWithMotherboard = false;
    _config.kbMode = (_stricmp(_config.mbMode.c_str(), "Flash") == 0) ? "Twinkle" : _config.mbMode;
    _config.kbColorHex = _config.mbColorHex;
    const int syncedBri = _config.mbBrightness > 0
                              ? ByKeyboardClient::HwBrightnessToPercent(
                                    ByKeyboardClient::PercentToHwBrightness(_config.mbBrightness))
                              : 100;
    _config.kbBrightness = std::clamp(syncedBri, 25, 100);
    _config.kbSpeed = std::clamp(1 + (_config.mbSpeed - 1) * 4 / 5, 1, 5);
    if (_draggingSlider != CID_KB_BRI_SLIDER && _draggingSlider != CID_LIGHT_KB_BRI_SLIDER)
        _liveKbBri = _config.kbBrightness;
    if (_draggingSlider != CID_KB_SPD_SLIDER) _liveKbSpd = _config.kbSpeed;
}

void D2dPanelApp::FocusInput(ControlId id) {
    _focusedInput = id;
    _replaceInput = true;
    if (id == CID_LIGHT_HEX_INPUT)
        _hexEditText = _config.mbColorHex;
    else
        _dpiEditText = std::to_string(_pendingDpi);
    _caretVisible = true;
    if (_hwnd) SetTimer(_hwnd, kTimerCaret, 530, nullptr);
}

void D2dPanelApp::CancelDrag() {
    const ControlId wasSlider = _draggingSlider;
    if (wasSlider == CID_DPI_SLIDER) {
        _pendingDpi = _dpiBeforeDrag;
        _dpiEditText = std::to_string(_pendingDpi);
    }
    _pressedId = _draggingSlider = _sliderAnimId = CID_NONE;
    SyncLiveSlidersFromState();
    if (!_demo &&
        (wasSlider == CID_KB_BRI_SLIDER || wasSlider == CID_LIGHT_KB_BRI_SLIDER ||
         (wasSlider == CID_LIGHT_BRI_SLIDER && _config.syncKbWithMotherboard)) &&
        _snap.keyboard.connected && !_snap.keyboard.isBluetooth) {
        const std::string& hex = _config.syncKbWithMotherboard ? _config.mbColorHex : _config.kbColorHex;
        const int bri = _config.syncKbWithMotherboard ? _config.mbBrightness : _config.kbBrightness;
        QueueKbRamPreview(_config.lightsEnabled && _config.kbEnabled && bri > 0, hex, bri);
    }
    if (_hwnd && GetCapture() == _hwnd) ReleaseCapture();
    RequestPaint();
}

void D2dPanelApp::UpdateSliderFromMouse(float dipX, bool commit) {
    float usable = std::max(10.0f, _dragTrackW - 2.0f * kSliderInset);
    float ratio = ClampF((dipX - (_dragTrackX + kSliderInset)) / usable, 0.0f, 1.0f);
    bool changed = false;
    auto update = [&](int& value, int next) {
        if (value != next) {
            changed = true;
            value = next;
        }
    };

    if (commit && (_confirmFlashVisible || _confirmLightVisible)) {
        _confirmFlashVisible = _confirmLightVisible = false;
        RequestPaint();
    }
    if (_draggingSlider == CID_LIGHT_BRI_SLIDER) {
        update(_liveBri, ((int)std::lround(ratio * 100.0f / 5.0f)) * 5);
        if (!commit && changed && !_demo && _config.syncKbWithMotherboard && _config.lightsEnabled &&
            _config.kbEnabled && _snap.keyboard.connected && !_snap.keyboard.isBluetooth) {
            const bool canSolidPreview = _stricmp(_config.mbMode.c_str(), "ColorCycle") != 0 &&
                                         _stricmp(_config.mbMode.c_str(), "Wave") != 0;
            if (canSolidPreview) QueueKbRamPreview(_liveBri > 0, _config.mbColorHex, _liveBri);
        }
        if (commit) {
            const bool masterChanged = (_liveBri > 0) != _config.lightsEnabled;
            _config.mbBrightness = _liveBri;
            SetMasterLighting(_liveBri > 0);
            QueueConfigSave();
            const std::string lbl = "亮度 " + std::to_string(_liveBri) + "%";
            if (!masterChanged && _liveBri > 0 && CanKbLivePreview(true)) {
                DispatchLighting(false, lbl, true, _config.syncRamWithMotherboard, false);
                QueueKbRamPreview(true, _config.mbColorHex, _liveBri);
                ScheduleKbCommit(lbl);
            } else {
                DispatchLighting(false, lbl, true, masterChanged || _config.syncRamWithMotherboard,
                                 masterChanged || _config.syncKbWithMotherboard);
            }
        }
    } else if (_draggingSlider == CID_RAM_BRI_SLIDER) {
        update(_liveRamBri, int(std::lround(ratio * 20)) * 5);
        if (commit) {
            _config.ramBrightness = _liveRamBri;
            QueueConfigSave();
            DispatchLighting(false, "内存灯亮度 " + std::to_string(_liveRamBri) + "%", false, true, false);
        }
    } else if (_draggingSlider == CID_KB_BRI_SLIDER || _draggingSlider == CID_LIGHT_KB_BRI_SLIDER) {
        update(_liveKbBri, int(std::lround(ratio * 4)) * 25);
        if (!commit && changed && !_demo && _snap.keyboard.connected && !_snap.keyboard.isBluetooth) {
            const std::string& mode = _config.syncKbWithMotherboard ? _config.mbMode : _config.kbMode;
            const bool canSolidPreview = _stricmp(mode.c_str(), "ColorCycle") != 0 &&
                                         _stricmp(mode.c_str(), "Wave") != 0 &&
                                         _stricmp(mode.c_str(), "Reactive") != 0 &&
                                         _stricmp(mode.c_str(), "Ripple") != 0;
            if (canSolidPreview) {
                const std::string& hex = _config.syncKbWithMotherboard ? _config.mbColorHex : _config.kbColorHex;
                QueueKbRamPreview(_liveKbBri > 0, hex, _liveKbBri);
            }
        }
        if (commit) {
            const bool needMaster = _liveKbBri > 0 && !_config.lightsEnabled;
            if (needMaster) SetMasterLighting(true);
            DetachKeyboardFromSync();
            _config.kbEnabled = _liveKbBri > 0;
            _config.kbBrightness = _liveKbBri;
            QueueConfigSave();
            const std::string lbl = "键盘亮度 " + std::to_string(_liveKbBri) + "%";
            if (!needMaster && _liveKbBri > 0 && CanKbLivePreview(false)) {
                SetStatus(lbl, 1);
                QueueKbRamPreview(true, _config.kbColorHex, _liveKbBri);
                ScheduleKbCommit(lbl);
            } else {
                DispatchLighting(false, lbl, needMaster, needMaster, true);
            }
        }
    } else if (_draggingSlider == CID_KB_SPD_SLIDER) {
        update(_liveKbSpd, 1 + int(std::lround(ratio * 4.0f)));
        if (commit) {
            DetachKeyboardFromSync();
            _config.kbSpeed = _liveKbSpd;
            QueueConfigSave();
            DispatchLighting(false, "键盘速度 L" + std::to_string(_liveKbSpd), false, false, true);
        }
    } else if (_draggingSlider == CID_LIGHT_SPD_SLIDER) {
        update(_liveSpd, 1 + (int)std::lround(ratio * 5.0f));
        if (commit) {
            _config.mbSpeed = _liveSpd;
            QueueConfigSave();
            DispatchLighting(false, "速度 L" + std::to_string(_liveSpd), true, _config.syncRamWithMotherboard,
                             _config.syncKbWithMotherboard);
        }
    } else if (_draggingSlider == CID_DPI_SLIDER) {
        int raw = 400 + (int)std::lround(ratio * 6000.0f);
        update(_pendingDpi, ((raw + 25) / 50) * 50);
        if (changed) _dpiEditText = std::to_string(_pendingDpi);
        if (commit) ApplyDpi(_pendingDpi);
    } else if (_draggingSlider == CID_FAN_MANUAL_SLIDER) {
        update(_liveFanManual, 25 + ((int)std::lround(ratio * 75.0f / 5.0f)) * 5);
        if (commit) CommitSingleFanManual();
    } else if (_draggingSlider == CID_FAN_CURVE_START_PCT) {
        update(_liveCurveStartPct, 25 + ((int)std::lround(ratio * 65.0f / 5.0f)) * 5);
        if (commit) CommitSingleFanCurve();
    } else if (_draggingSlider == CID_FAN_CURVE_START_TEMP) {
        int maxFull = SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex) ? 80 : 85;
        int nextStart = 20 + (int)std::lround(ratio * 40.0f);
        update(_liveCurveStartTemp, nextStart);
        if (_liveCurveFullTemp < _liveCurveStartTemp + 10) {
            _liveCurveFullTemp = std::min(maxFull, _liveCurveStartTemp + 10);
            _liveCurveStartTemp = std::min(_liveCurveStartTemp, _liveCurveFullTemp - 10);
        }
        if (commit) CommitSingleFanCurve();
    } else if (_draggingSlider == CID_FAN_CURVE_FULL_TEMP) {
        int maxFull = SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex) ? 80 : 85;
        int nextFull = 45 + (int)std::lround(ratio * (float)(maxFull - 45));
        update(_liveCurveFullTemp, nextFull);
        if (_liveCurveStartTemp > _liveCurveFullTemp - 10) {
            _liveCurveStartTemp = std::max(20, _liveCurveFullTemp - 10);
        }
        if (commit) CommitSingleFanCurve();
    }
    if (changed && !commit) {
        if (_draggingSlider >= CID_FAN_CURVE_START_PCT && _draggingSlider <= CID_FAN_CURVE_FULL_TEMP)
            RepaintViewport(FanDrawerY() + 38, FanDrawerY() + 164);
        else
            PaintControlRow(_draggingSlider, _draggingSlider == CID_DPI_SLIDER ? 42.0f : 3.0f, 3.0f);
    }
}

void D2dPanelApp::HandleClick(ControlId id) {
    if (id >= CID_PAGE_MOUSE && id <= CID_PAGE_LIGHTING) {
        SelectPage(Page(id - CID_PAGE_MOUSE));
        PaintControls(id);
        return;
    }
    const auto* hit = Hit(id);
    if (!hit || !hit->enabled) return;
    const bool hadFocus = _focusedInput != CID_NONE;
    if (_confirmLightVisible && id != CID_LIGHT_CONFIRM && id != CID_LIGHT_CANCEL && id != CID_LIGHT_SAVE_FLASH) {
        _confirmLightVisible = false;
        RequestPaint();
    }
    if (_confirmFlashVisible && id != CID_CONFIRM_YES && id != CID_CONFIRM_NO && id != CID_FLASH_SLOT1) {
        _confirmFlashVisible = false;
        RequestPaint();
    }
    if (id != CID_LIGHT_HEX_INPUT && id != CID_DPI_CUSTOM_INPUT && id != CID_LIGHT_HEX_APPLY &&
        id != CID_DPI_CUSTOM_APPLY && id != CID_DPI_CUSTOM_SAVE)
        _focusedInput = CID_NONE;

    if (id == CID_LIGHT_MASTER_TOGGLE) {
        SetMasterLighting(!_config.lightsEnabled);
        QueueConfigSave();
        DispatchLighting(false, _config.lightsEnabled ? "灯光已开启" : "已一键关灯", true, true, true);
    } else if (id == CID_LIGHT_SAVE_FLASH) {
        _confirmLightVisible = !_confirmLightVisible;
        if (_confirmLightVisible) _reveal = CID_LIGHT_CONFIRM;
    } else if (id == CID_LIGHT_CANCEL || id == CID_LIGHT_CONFIRM) {
        _confirmLightVisible = false;
        if (id == CID_LIGHT_CONFIRM) DispatchLighting(true, "已写入主板闪存", true, false, false);
    } else if (id >= CID_LIGHT_MODE_0 && id <= CID_LIGHT_MODE_4) {
        int idx = id - CID_LIGHT_MODE_0;
        const bool wasOff = !_config.lightsEnabled;
        SetMasterLighting(true);
        _config.mbMode = kMbModeIds[idx];
        QueueConfigSave();
        DispatchLighting(false, WideToUtf8(kMbModeLabelsW[idx]), true, wasOff || _config.syncRamWithMotherboard,
                         wasOff || _config.syncKbWithMotherboard);
    } else if (id >= CID_LIGHT_SWATCH_0 && id <= CID_LIGHT_SWATCH_7) {
        int idx = id - CID_LIGHT_SWATCH_0;
        const bool wasOff = !_config.lightsEnabled;
        SetMasterLighting(true);
        _config.mbColorHex = kSwatchHexes[idx];
        _hexEditText = _config.mbColorHex;
        QueueConfigSave();
        const std::string lbl(kSwatchNamesU8[idx]);
        if (!wasOff && CanKbLivePreview(true)) {
            DispatchLighting(false, lbl, true, _config.syncRamWithMotherboard, false);
            QueueKbRamPreview(true, _config.mbColorHex, _config.mbBrightness);
            ScheduleKbCommit(lbl);
        } else {
            DispatchLighting(false, lbl, true, wasOff || _config.syncRamWithMotherboard,
                             wasOff || _config.syncKbWithMotherboard);
        }
    } else if (id == CID_LIGHT_HEX_INPUT) {
        FocusInput(id);
    } else if (id == CID_LIGHT_HEX_APPLY) {
        ApplyTypedHex();
        return;
    } else if (id == CID_RAM_SYNC_BTN) {
        _config.syncRamWithMotherboard = !_config.syncRamWithMotherboard;
        if (!_config.syncRamWithMotherboard && _config.ramEnabled) _reveal = CID_RAM_BRI_SLIDER;
        QueueConfigSave();
        DispatchLighting(false, _config.syncRamWithMotherboard ? "内存已同步主板" : "内存独立调色", false, true, false);
    } else if (id == CID_RAM_ENABLE_TOGGLE) {
        _config.ramEnabled = !_config.ramEnabled;
        if (!_config.syncRamWithMotherboard && _config.ramEnabled) _reveal = CID_RAM_BRI_SLIDER;
        QueueConfigSave();
        DispatchLighting(false, _config.ramEnabled ? "内存灯已开" : "内存灯已关", false, true, false);
    } else if (id >= CID_RAM_SWATCH_0 && id <= CID_RAM_SWATCH_7) {
        int idx = id - CID_RAM_SWATCH_0;
        _config.ramEnabled = true;
        _config.ramColorHex = kSwatchHexes[idx];
        _config.ramMode = "Static";
        QueueConfigSave();
        DispatchLighting(false, "内存: " + std::string(kSwatchNamesU8[idx]), false, true, false);
    } else if (id == CID_LIGHT_KB_SYNC_BTN || id == CID_KB_SYNC_BTN) {
        _config.syncKbWithMotherboard = !_config.syncKbWithMotherboard;
        if (_config.syncKbWithMotherboard) {
            if (_config.lightsEnabled && !_config.kbEnabled) _config.kbEnabled = true;
        } else {
            if (_config.kbEnabled && _config.kbBrightness == 0) {
                _config.kbBrightness = 100;
                _liveKbBri = 100;
            }
            if (id == CID_LIGHT_KB_SYNC_BTN && _config.kbEnabled) _reveal = CID_LIGHT_KB_BRI_SLIDER;
        }
        QueueConfigSave();
        DispatchLighting(false, _config.syncKbWithMotherboard ? "键盘已同步主板" : "键盘独立调色", false, false, true);
    } else if (id == CID_LIGHT_KB_ENABLE_TOGGLE || id == CID_KB_ENABLE_TOGGLE) {
        const bool nextOn = !(_config.lightsEnabled && _config.kbEnabled);
        const bool needMaster = nextOn && !_config.lightsEnabled;
        if (needMaster) SetMasterLighting(true);
        _config.kbEnabled = nextOn;
        if (nextOn && _config.kbBrightness == 0) {
            _config.kbBrightness = 100;
            _liveKbBri = 100;
        }
        if (id == CID_LIGHT_KB_ENABLE_TOGGLE && !_config.syncKbWithMotherboard && _config.kbEnabled)
            _reveal = CID_LIGHT_KB_BRI_SLIDER;
        QueueConfigSave();
        DispatchLighting(false, nextOn ? "键盘灯已开" : "键盘灯已关", needMaster, needMaster, true);
    } else if (id >= CID_KB_MODE_0 && id <= CID_KB_MODE_4) {
        int idx = id - CID_KB_MODE_0;
        const bool needMaster = !_config.lightsEnabled;
        if (needMaster) SetMasterLighting(true);
        DetachKeyboardFromSync();
        _config.kbEnabled = true;
        if (_config.kbBrightness == 0) {
            _config.kbBrightness = 100;
            _liveKbBri = 100;
        }
        _config.kbMode = kKbModeIds[idx];
        QueueConfigSave();
        DispatchLighting(false, "键盘 · " + WideToUtf8(kKbModeLabelsW[idx]), needMaster, needMaster, true);
    } else if ((id >= CID_KB_SWATCH_0 && id <= CID_KB_SWATCH_7) ||
               (id >= CID_LIGHT_KB_SWATCH_0 && id <= CID_LIGHT_KB_SWATCH_7)) {
        int idx = (id >= CID_KB_SWATCH_0 && id <= CID_KB_SWATCH_7) ? (id - CID_KB_SWATCH_0)
                                                                   : (id - CID_LIGHT_KB_SWATCH_0);
        const bool needMaster = !_config.lightsEnabled;
        if (needMaster) SetMasterLighting(true);
        DetachKeyboardFromSync();
        _config.kbEnabled = true;
        if (_config.kbBrightness == 0) {
            _config.kbBrightness = 100;
            _liveKbBri = 100;
        }
        if (_stricmp(_config.kbMode.c_str(), "ColorCycle") == 0 || _stricmp(_config.kbMode.c_str(), "Wave") == 0)
            _config.kbMode = "Static";
        _config.kbColorHex = kSwatchHexes[idx];
        QueueConfigSave();
        const std::string lbl = "键盘: " + std::string(kSwatchNamesU8[idx]);
        if (!needMaster && CanKbLivePreview(false)) {
            SetStatus(lbl, 1);
            QueueKbRamPreview(true, _config.kbColorHex, _config.kbBrightness);
            ScheduleKbCommit(lbl);
        } else {
            DispatchLighting(false, lbl, needMaster, needMaster, true);
        }
    } else if (id >= CID_KB_SLEEP_0 && id <= CID_KB_SLEEP_4) {
        int mins = kKbSleepVals[id - CID_KB_SLEEP_0];
        _snap.keyboard.sleepMinutes = mins;
        ApplyKeyboardSettings(mins, _snap.keyboard.knobLightingMode, _snap.keyboard.winKeyLocked,
                              _snap.keyboard.debounceLevel,
                              mins == 0 ? "键盘休眠: 常亮" : "键盘休眠: " + std::to_string(mins) + " 分钟");
    } else if (id == CID_KB_KNOB_MEDIA || id == CID_KB_KNOB_LIGHT) {
        bool lightMode = (id == CID_KB_KNOB_LIGHT);
        _snap.keyboard.knobLightingMode = lightMode;
        ApplyKeyboardSettings(_snap.keyboard.sleepMinutes, lightMode, _snap.keyboard.winKeyLocked,
                              _snap.keyboard.debounceLevel, lightMode ? "旋钮: 灯效模式" : "旋钮: 音量模式");
    } else if (id == CID_KB_WINLOCK_TOGGLE) {
        bool locked = !_snap.keyboard.winKeyLocked;
        _snap.keyboard.winKeyLocked = locked;
        ApplyKeyboardSettings(_snap.keyboard.sleepMinutes, _snap.keyboard.knobLightingMode, locked,
                              _snap.keyboard.debounceLevel, locked ? "Win 键已锁定" : "Win 键已解锁");
    } else if (id >= CID_KB_DEBOUNCE_0 && id <= CID_KB_DEBOUNCE_2) {
        int idx = id - CID_KB_DEBOUNCE_0;
        int lvl = kKbDebounceVals[idx];
        _snap.keyboard.debounceLevel = lvl;
        ApplyKeyboardSettings(_snap.keyboard.sleepMinutes, _snap.keyboard.knobLightingMode, _snap.keyboard.winKeyLocked,
                              lvl, "按键防抖: " + WideToUtf8(kKbDebounceLabelsW[idx]));
    } else if (id == CID_ADMIN_ELEVATE) {
        _closeRequestedByElevate = true;
        ClosePanel();
    } else if (id == CID_FAN_ALL_TOGGLE) {
        _showAllFans = !_showAllFans;
        if (!_showAllFans) _fanDrawerOpen = false;
    } else if (id >= CID_FAN_PROFILE_0 && id <= CID_FAN_PROFILE_4) {
        int idx = id - CID_FAN_PROFILE_0;
        DispatchFanProfile(kFanProfIds[idx], WideToUtf8(kFanProfLabelsW[idx]));
    } else if (id >= CID_FAN_TILE_0 && id <= CID_FAN_TILE_5) {
        int idx = id - CID_FAN_TILE_0;
        if (_fanDrawerOpen && _selectedFanIndex == idx)
            _fanDrawerOpen = false;
        else {
            _selectedFanIndex = idx;
            _fanDrawerOpen = true;
            SyncLiveSlidersFromState();
            _reveal = FanManual() ? CID_FAN_MANUAL_SLIDER : CID_FAN_CURVE_FULL_TEMP;
        }
    } else if (id == CID_FAN_DRAWER_CLOSE) {
        _fanDrawerOpen = false;
    } else if (id == CID_FAN_DRAWER_AUTO) {
        SetSelectedFanMode(false);
        _reveal = CID_FAN_CURVE_FULL_TEMP;
    } else if (id == CID_FAN_DRAWER_MANUAL) {
        SetSelectedFanMode(true);
    } else if (id >= CID_RATE_0 && id <= CID_RATE_3) {
        ApplyReportRate(kRateVals[id - CID_RATE_0]);
    } else if (id == CID_ONBOARD_MODE) {
        ApplyOnboardMode(true);
    } else if (id == CID_HOST_MODE) {
        ApplyOnboardMode(false);
    } else if (id == CID_FLASH_SLOT1) {
        _confirmFlashVisible = !_confirmFlashVisible;
        if (_confirmFlashVisible) _reveal = CID_CONFIRM_YES;
    } else if (id == CID_CONFIRM_NO) {
        _confirmFlashVisible = false;
    } else if (id == CID_CONFIRM_YES) {
        _confirmFlashVisible = false;
        ExecuteFlashSlot1();
    } else if (id == CID_DPI_FINETUNE_TOGGLE) {
        _dpiFineTuneOpen = !_dpiFineTuneOpen;
        if (_dpiFineTuneOpen) _reveal = CID_DPI_CUSTOM_INPUT;
    } else if (id >= CID_DPI_PRESET_0 && id <= CID_DPI_PRESET_4) {
        int slot = id - CID_DPI_PRESET_0;
        _selectedPresetSlot = slot;
        _config.defaultDpiIndex = slot;
        QueueConfigSave();
        ApplyDpi(_config.dpiPresets[slot]);
    } else if (id == CID_DPI_CUSTOM_INPUT) {
        FocusInput(id);
    } else if (id == CID_DPI_CUSTOM_APPLY) {
        ApplyTypedDpi();
        return;
    } else if (id == CID_DPI_CUSTOM_SAVE) {
        int v = std::atoi(_dpiEditText.c_str());
        if (v < 100 || v > 25600) {
            _footerStatus = L"DPI 范围 100–25600";
            _footerTone = 3;
            RepaintFooter();
            return;
        } else {
            v = ((v + 25) / 50) * 50;
            _focusedInput = CID_NONE;
            _config.dpiPresets[_selectedPresetSlot] = v;
            QueueConfigSave();
            if (_snap.mouse.connected && _snap.mouse.hasDpi)
                ApplyDpi(v);
            else
                _pendingDpi = v;
            SetStatus("档位 #" + std::to_string(_selectedPresetSlot + 1) + " → " + std::to_string(v) + " DPI", 1);
            RepaintViewport(138, kPresetY + 38 + kFineH);
            return;
        }
    } else if (id == CID_AUTOSTART_TOGGLE) {
        if (_demo) {
            _autoStartChecked = !_autoStartChecked;
            return;
        }
        if (!_autoStartBusy) {
            bool target = !_autoStartChecked;
            _autoStartBusy = true;
            _autoStartChecked = target;
            _footerStatus = target ? L"正在配置受保护自启…" : L"正在移除自启任务…";
            _footerTone = 0;
            {
                std::lock_guard<std::mutex> lk(_mbQMutex);
                _mbQ.push([this, target]() {
                    std::string err;
                    bool ok = SetAutoStart(target, err);
                    if (ok) {
                        _shm.SetAutoStartState(target);
                    }
                    PostUi([this, ok, target, err]() {
                        _autoStartBusy = false;
                        if (ok) {
                            _footerStatus = target ? L"已开启开机自启" : L"已关闭开机自启";
                            _footerTone = 1;
                        } else {
                            _autoStartChecked = !target;
                            _footerStatus = Utf8ToWide(err.empty() ? "需管理员权限" : err);
                            _footerTone = 3;
                        }
                        RepaintFooter();
                    });
                });
            }
            SetEvent(_mbQSignal.Get());
        }
    } else if (id == CID_REFRESH_BTN) {
        if (_demo) return;
        ReloadLighting();
        NotifyDaemonSync(true);
        _footerStatus = L"正在重探硬件…";
        _footerTone = 0;
        _refreshBoard = _refreshMouse = _refreshKeyboard = true;
        _mbForceRescan = true;
        _mbRefreshPending = true;
        SetEvent(_mbQSignal.Get());
        _mouseForceRescan = true;
        _mouseRefreshPending = true;
        _kbForceRescan = true;
        _kbRefreshPending = true;
        SetEvent(_mouseQSignal.Get());
    } else if (id == CID_THEME_BTN) {
        _isDark = !_isDark;
        _config.theme = _isDark ? "dark" : "light";
        QueueConfigSave();
        if (_useDwmAcrylic) ApplyDwmBackdrop();
    } else if (id == CID_EXIT_BTN) {
        _closeRequestedByExit = true;
        ClosePanel();
        return;
    }

    if (hadFocus || _focusedInput != CID_NONE)
        RequestPaint();
    else if (id == CID_AUTOSTART_TOGGLE || id == CID_REFRESH_BTN) {
        RepaintFooter();
        PaintControls(id);
    } else if (id >= CID_DPI_PRESET_0 && id <= CID_DPI_PRESET_4)
        RepaintViewport(138, kPresetY + 38 + (_dpiFineTuneOpen ? kFineH : 0));
    else if (id >= CID_RATE_0 && id <= CID_HOST_MODE)
        RepaintViewport(kRateY - 36 + (_dpiFineTuneOpen ? kFineH : 0));
    else if (id >= CID_FAN_PROFILE_0 && id <= CID_FAN_PROFILE_4)
        RepaintViewport(140, 214);
    else
        RequestPaint();
}

void D2dPanelApp::MoveKeyboardFocus(int delta) {
    if (_hits.empty()) return;
    const int n = int(_hits.size());
    int i = Hit(_keyFocus) ? _hitIndex[_keyFocus] : delta > 0 ? -1 : 0;
    _focusedInput = CID_NONE;
    _hoverId = CID_NONE;
    _tooltipShown = false;
    for (int k = 0; k < n; ++k) {
        i = (i + delta + n) % n;
        if (!_hits[i].enabled) continue;
        _keyFocus = _hits[i].id;
        Reveal(_keyFocus);
        RequestPaint();
        return;
    }
}

void D2dPanelApp::HandleKeyDown(WPARAM vk) {
    if (!_demo && _snap.keyboard.asleep && (_page == Page::Keyboard || _page == Page::Lighting)) {
        const ULONGLONG now = GetTickCount64();
        if (now - _lastKbWakeKickTick > 1500) {
            _lastKbWakeKickTick = now;
            _kbRefreshPending = true;
            if (_mouseQSignal.Valid()) SetEvent(_mouseQSignal.Get());
        }
    }
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (vk == VK_ESCAPE) {
        if (_draggingSlider != CID_NONE)
            CancelDrag();
        else if (_focusedInput != CID_NONE) {
            _focusedInput = CID_NONE;
            RequestPaint();
        } else if (_confirmFlashVisible || _confirmLightVisible) {
            _confirmFlashVisible = _confirmLightVisible = false;
            RequestPaint();
        } else if (_page == Page::Cooling && _fanDrawerOpen) {
            _fanDrawerOpen = false;
            RequestPaint();
        } else if (_page == Page::Mouse && _dpiFineTuneOpen) {
            _dpiFineTuneOpen = false;
            RequestPaint();
        } else
            ClosePanel();
        return;
    }
    if (_pressedId != CID_NONE) return;
    if (ctrl && vk >= '1' && vk <= '4') {
        SelectPage(Page(vk - '1'));
        return;
    }
    if (vk == VK_TAB) {
        const int delta = (GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1;
        if (ctrl)
            SelectPage(Page((int(_page) + delta + 4) % 4));
        else
            MoveKeyboardFocus(delta);
        return;
    }
    if (vk == VK_F5) {
        HandleClick(CID_REFRESH_BTN);
        return;
    }
    if (_focusedInput != CID_NONE) {
        if (vk == VK_RETURN) {
            if (_focusedInput == CID_LIGHT_HEX_INPUT)
                ApplyTypedHex();
            else
                ApplyTypedDpi();
            return;
        }
        const bool hex = _focusedInput == CID_LIGHT_HEX_INPUT;
        std::string& edit = hex ? _hexEditText : _dpiEditText;
        if (vk == VK_BACK || vk == VK_DELETE) {
            if (_replaceInput)
                edit.clear();
            else if (!edit.empty() && vk == VK_BACK)
                edit.pop_back();
            _replaceInput = false;
        } else if (ctrl && vk == 'A') {
            _replaceInput = true;
        } else if (ctrl && vk == 'V' && OpenClipboard(_hwnd)) {
            std::string value;
            if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                if (auto* ws = static_cast<const wchar_t*>(GlobalLock(h))) {
                    const size_t capacity = std::min<size_t>(GlobalSize(h) / sizeof(wchar_t), 64);
                    value = TrimAscii(WideToUtf8(std::wstring(ws, wcsnlen(ws, capacity))));
                    GlobalUnlock(h);
                }
            }
            CloseClipboard();
            if (hex)
                value = AppConfig::NormalizeHex(value, "");
            else if (value.size() > 5 || value.find_first_not_of("0123456789") != std::string::npos)
                value.clear();
            if (value.empty()) {
                SetStatus(hex ? "请粘贴 #RRGGBB 色值" : "请粘贴有效 DPI 数字", 2);
                return;
            }
            edit = std::move(value);
            _replaceInput = false;
        } else
            return;
        _caretVisible = true;
        PaintControls(_focusedInput);
        return;
    }
    if (vk == VK_PRIOR || vk == VK_NEXT || vk == VK_HOME || vk == VK_END) {
        _scrollOffset = vk == VK_HOME ? 0
                        : vk == VK_END
                            ? _layout.MaxScroll()
                            : ClampF(_scrollOffset + (vk == VK_NEXT ? 1 : -1) * _layout.viewHeight * 0.8f, 0,
                                     _layout.MaxScroll());
        _keyFocus = CID_NONE;
        RequestPaint();
        return;
    }
    const auto* hit = Hit(_keyFocus);
    if (!hit || !hit->enabled) return;
    if (vk == VK_RETURN || vk == VK_SPACE) {
        if (!IsSlider(_keyFocus)) HandleClick(_keyFocus);
        return;
    }
    if (vk != VK_LEFT && vk != VK_RIGHT && vk != VK_DOWN && vk != VK_UP) return;
    const int delta = vk == VK_RIGHT || vk == VK_UP ? 1 : -1;
    if (IsSlider(_keyFocus)) {
        if (_keyFocus == CID_DPI_SLIDER)
            ApplyDpi(std::clamp(_pendingDpi + delta * 50, 100, 25600));
        else {
            int value = 0, low = 0, high = 100, step = 5;
            switch (_keyFocus) {
            case CID_LIGHT_BRI_SLIDER:
                value = _liveBri;
                break;
            case CID_RAM_BRI_SLIDER:
                value = _liveRamBri;
                break;
            case CID_KB_BRI_SLIDER:
            case CID_LIGHT_KB_BRI_SLIDER:
                value = _liveKbBri;
                step = 25;
                break;
            case CID_KB_SPD_SLIDER:
                value = _liveKbSpd;
                low = 1;
                high = 5;
                step = 1;
                break;
            case CID_LIGHT_SPD_SLIDER:
                value = _liveSpd;
                low = 1;
                high = 6;
                step = 1;
                break;
            case CID_FAN_MANUAL_SLIDER:
                value = _liveFanManual;
                low = 25;
                break;
            case CID_FAN_CURVE_START_PCT:
                value = _liveCurveStartPct;
                low = 25;
                high = 90;
                break;
            case CID_FAN_CURVE_START_TEMP:
                value = _liveCurveStartTemp;
                low = 20;
                high = 60;
                step = 1;
                break;
            case CID_FAN_CURVE_FULL_TEMP:
                value = _liveCurveFullTemp;
                low = 45;
                step = 1;
                high = SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex) ? 80 : 85;
                break;
            default:
                return;
            }
            _draggingSlider = _keyFocus;
            _dragTrackX = hit->x;
            _dragTrackW = hit->w;
            const float ratio = float(std::clamp(value + delta * step, low, high) - low) / (high - low);
            UpdateSliderFromMouse(hit->x + kSliderInset + ratio * (hit->w - 2 * kSliderInset), true);
            _draggingSlider = CID_NONE;
        }
        RequestPaint();
    } else
        MoveKeyboardFocus(vk == VK_RIGHT || vk == VK_DOWN ? 1 : -1);
}

void D2dPanelApp::HandleChar(wchar_t ch) {
    const bool hex = _focusedInput == CID_LIGHT_HEX_INPUT;
    if (!hex && _focusedInput != CID_DPI_CUSTOM_INPUT) return;
    auto& edit = hex ? _hexEditText : _dpiEditText;
    if (ch >= L'a' && ch <= L'f') ch = wchar_t(ch - L'a' + L'A');
    if (!(ch >= L'0' && ch <= L'9') &&
        !(hex && ((ch >= L'A' && ch <= L'F') || (ch == L'#' && (edit.empty() || _replaceInput)))))
        return;
    if (_replaceInput) edit.clear();
    _replaceInput = false;
    if (edit.size() >= (hex ? (!edit.empty() && edit.front() == '#' ? 7u : 6u) : 5u)) return;
    edit.push_back(char(ch));
    _caretVisible = true;
    if (_hwnd) SetTimer(_hwnd, kTimerCaret, 530, nullptr);
    PaintControls(_focusedInput);
}

} // namespace checore
