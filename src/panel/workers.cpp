#include "panel/app.hpp"
#include "panel/state.hpp"

namespace checore {
using namespace panel;

void D2dPanelApp::PostUi(std::function<void()> fn) {
    std::lock_guard<std::mutex> lk(_uiSyncLock);
    const bool wakeUi = _uiCallbacks.empty() && _hwnd;
    _uiCallbacks.push(std::move(fn));
    if (wakeUi) PostMessageW(_hwnd, WM_APP_UI_CALLBACK, 0, 0);
}

void D2dPanelApp::DrainUiCallbacks() {
    std::queue<std::function<void()>> batch;
    {
        std::lock_guard<std::mutex> lk(_uiSyncLock);
        std::swap(batch, _uiCallbacks);
    }
    while (!batch.empty()) {
        batch.front()();
        batch.pop();
    }
}

void D2dPanelApp::SetStatus(const std::string& utf8Msg, int tone) {
    PostUi([this, utf8Msg, tone]() {
        std::wstring next = Utf8ToWide(utf8Msg);
        if (_footerStatus == next && _footerTone == tone) return;
        _footerStatus = std::move(next);
        _footerTone = tone;
        RepaintFooter();
    });
}

void D2dPanelApp::RefreshFinished(int group) {
    bool& pending = group == 1 ? _refreshMouse : group == 2 ? _refreshKeyboard : _refreshBoard;
    if (!pending) return;
    pending = false;
    if (!_refreshMouse && !_refreshKeyboard && !_refreshBoard) {
        _footerStatus = L"检测完成";
        _footerTone = 1;
        RepaintFooter();
    }
}

void D2dPanelApp::NotifyDaemonSync(bool configChanged) {
    SharedSnapshotShm cur = {};
    if (_shm.ReadCopy(cur)) {
        HWND dh = reinterpret_cast<HWND>((uintptr_t)cur.daemonHwnd);
        if (dh && IsWindow(dh)) PostMessageW(dh, WM_APP_SYNC_FROM_PANEL, configChanged ? 0 : 1, 0);
    }
}

DWORD WINAPI D2dPanelApp::MbWorkerThunk(LPVOID param) {
    if (auto* self = reinterpret_cast<D2dPanelApp*>(param)) self->MbWorkerLoop();
    return 0;
}

DWORD WINAPI D2dPanelApp::MouseWorkerThunk(LPVOID param) {
    if (auto* self = reinterpret_cast<D2dPanelApp*>(param)) self->MouseWorkerLoop();
    return 0;
}

bool D2dPanelApp::StartWorkers() {
    _stopWorkersEvent.Reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    _mbQSignal.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    _mouseQSignal.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!_stopWorkersEvent.Valid() || !_mbQSignal.Valid() || !_mouseQSignal.Valid()) return false;
    _mbWorker.Reset(CreateThread(nullptr, 256 * 1024, &D2dPanelApp::MbWorkerThunk, this,
                                 STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    _mouseWorker.Reset(CreateThread(nullptr, 256 * 1024, &D2dPanelApp::MouseWorkerThunk, this,
                                    STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    return _mbWorker.Valid() && _mouseWorker.Valid();
}

void D2dPanelApp::StopAndDrainWorkers() {
    if (!_stopWorkersEvent.Valid()) return;
    // The window is already hidden. No worker may outlive its queues or COM owner.
    SetEvent(_stopWorkersEvent.Get());
    if (_mbQSignal.Valid()) SetEvent(_mbQSignal.Get());
    if (_mouseQSignal.Valid()) SetEvent(_mouseQSignal.Get());
    if (_mbWorker.Valid()) {
        WaitForSingleObject(_mbWorker.Get(), INFINITE);
        _mbWorker.Reset();
    }
    if (_mouseWorker.Valid()) {
        WaitForSingleObject(_mouseWorker.Get(), INFINITE);
        _mouseWorker.Reset();
    }
}

void D2dPanelApp::MbWorkerLoop() {
    HANDLE waits[2] = {_stopWorkersEvent.Get(), _mbQSignal.Get()};
    while (true) {
        std::function<void()> action;
        std::optional<AppConfig> configToSave;
        bool hasLight = false;
        uint64_t lightGen = 0;
        uint64_t kbLightGen = 0;
        LightingRequest lReq;
        std::string lLabel;
        bool hasKbPreview = false;
        KbRamPreviewReq kbPreview{};
        bool doRefresh = false, force = false;
        uint64_t genBefore = 0;
        bool stopping = (WaitForSingleObject(_stopWorkersEvent.Get(), 0) == WAIT_OBJECT_0);

        {
            std::lock_guard<std::mutex> lk(_mbQMutex);
            configToSave.swap(_pendingConfig);
            if (!_mbQ.empty()) {
                action = std::move(_mbQ.front());
                _mbQ.pop();
            } else {
                if (_hasCoalescedKbPreview) {
                    hasKbPreview = true;
                    kbPreview = _coalescedKbPreview;
                    _hasCoalescedKbPreview = false;
                }
                if (_hasCoalescedLight) {
                    hasLight = true;
                    lightGen = _coalescedLightGen;
                    kbLightGen = _coalescedKbGen;
                    lReq = std::move(_coalescedLightReq);
                    lLabel = _coalescedLightLabel;
                    _hasCoalescedLight = false;
                }
                if (!hasKbPreview && !hasLight && !stopping && _mbRefreshPending.exchange(false)) {
                    doRefresh = true;
                    genBefore = _mbWriteGen.load();
                    force = _mbForceRescan.exchange(false);
                }
            }
        }

        if (!configToSave && !action && !hasKbPreview && !hasLight && !doRefresh) {
            if (stopping) break;
            WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            continue;
        }

        if (configToSave) {
            std::string err;
            if (!configToSave->Save(err))
                SetStatus(err, 2);
            else if (!stopping)
                NotifyDaemonSync(true);
        }

        if (action) {
            action();
        } else if (hasKbPreview || hasLight) {
            if (hasKbPreview &&
                !_hub.Keyboard().PreviewLighting(kbPreview.scene, {&_kbLightGen, kbPreview.gen}, &_shm) &&
                _kbLightGen.load() == kbPreview.gen) {
                SetStatus("键盘实时灯效不可用", 2);
            }
            if (hasLight) SendLighting(lReq, lLabel, lightGen, kbLightGen);
        } else if (doRefresh) {
            SystemSnapshot mb = _hub.ReadMotherboardSnapshot(force);
            if (_mbWriteGen.load() != genBefore) {
                if (force) PostUi([this] { RefreshFinished(0); });
                continue;
            }
            _shm.WriteMotherboard(mb, false);
            PostUi([this, mb = std::move(mb), genBefore, force]() mutable {
                if (force) RefreshFinished(0);
                if (_mbWriteGen.load() != genBefore || MbVisualEquals(_snap, mb)) return;
                const bool lightsChanged = _snap.isAdmin != mb.isAdmin ||
                                           _snap.motherboardRgb.connected != mb.motherboardRgb.connected ||
                                           _snap.ramRgb.available != mb.ramRgb.available ||
                                           _snap.ramRgb.dimms.size() != mb.ramRgb.dimms.size();
                bool layoutChanged = _snap.fans.connected != mb.fans.connected ||
                                     _snap.fans.hasTrustedBiosBaseline != mb.fans.hasTrustedBiosBaseline ||
                                     _snap.fans.channels.size() != mb.fans.channels.size() ||
                                     _snap.isAdmin != mb.isAdmin;
                for (size_t i = 0; !layoutChanged && i < mb.fans.channels.size(); ++i) {
                    const auto& prev = _snap.fans.channels[i];
                    const auto& cur = mb.fans.channels[i];
                    layoutChanged = prev.isPresent != cur.isPresent || prev.index != cur.index ||
                                    prev.isAuto != cur.isAuto || (prev.rpm > 0) != (cur.rpm > 0);
                }
                _snap.isAdmin = mb.isAdmin;
                _snap.motherboardRgb = std::move(mb.motherboardRgb);
                _snap.fans = std::move(mb.fans);
                _snap.ramRgb = std::move(mb.ramRgb);
                if (!_snap.fans.connected) _fanDrawerOpen = false;
                SyncLiveSlidersFromState();
                if (_page == Page::Cooling) {
                    if (layoutChanged)
                        RequestPaint();
                    else
                        RepaintViewport();
                } else if (_page == Page::Lighting && lightsChanged)
                    RequestPaint();
            });
        }
    }
    // CRITICAL: Release all WMI COM proxies and call CoUninitialize on THIS exact worker thread before exit!
    _hub.ShutdownWmi();
}

void D2dPanelApp::MouseWorkerLoop() {
    HANDLE waits[2] = {_stopWorkersEvent.Get(), _mouseQSignal.Get()};
    while (true) {
        MouseAction action{};
        bool refreshMouse = false, forceMouse = false;
        bool refreshKb = false, forceKb = false, checkWiredKb = false;
        uint64_t genBefore = 0;
        uint64_t kbGenBefore = 0;
        uint64_t kbSetGenBefore = 0;
        const bool stopping = WaitForSingleObject(_stopWorkersEvent.Get(), 0) == WAIT_OBJECT_0;
        {
            std::lock_guard<std::mutex> lock(_mouseQMutex);
            if (!_mouseQ.empty()) {
                action = std::move(_mouseQ.front());
                _mouseQ.pop();
            } else if (!stopping && _mouseRefreshPending.exchange(false)) {
                refreshMouse = true;
                forceMouse = _mouseForceRescan.exchange(false);
                genBefore = _mouseWriteGen.load();
            } else if (!stopping && _kbRefreshPending.exchange(false)) {
                _kbWiredCheckPending.store(false);
                refreshKb = true;
                forceKb = _kbForceRescan.exchange(false);
                kbGenBefore = _kbWriteGen.load();
                kbSetGenBefore = _kbSettingGen.load();
            } else if (!stopping && _kbWiredCheckPending.exchange(false)) {
                checkWiredKb = true;
                kbGenBefore = _kbWriteGen.load();
                kbSetGenBefore = _kbSettingGen.load();
            }
        }
        if (checkWiredKb && !ByKeyboardClient::IsWiredDevicePresent()) {
            refreshKb = true;
            forceKb = true;
        }
        if (action.run)
            action.run(action.gen);
        else if (!refreshMouse && !refreshKb && !checkWiredKb) {
            if (stopping) break;
            WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        } else if (refreshMouse) {
            MouseSnapshot ms = _hub.ReadMouseSnapshot(forceMouse);
            if (_mouseWriteGen.load() != genBefore) {
                if (forceMouse) PostUi([this] { RefreshFinished(1); });
                continue;
            }
            _shm.WriteMouse(ms);
            PostUi([this, ms = std::move(ms), genBefore, forceMouse]() mutable {
                if (forceMouse) RefreshFinished(1);
                if (_mouseWriteGen.load() != genBefore || MouseVisualEquals(_snap.mouse, ms)) return;
                const auto& prev = _snap.mouse;
                const bool layoutChanged = prev.connected != ms.connected || prev.hasDpi != ms.hasDpi ||
                                           prev.hasReportRate != ms.hasReportRate ||
                                           prev.supportedReportRatesHz != ms.supportedReportRatesHz ||
                                           prev.hasOnboardProfiles != ms.hasOnboardProfiles ||
                                           prev.onboardProfileFormat != ms.onboardProfileFormat;
                const bool heroOnly =
                    prev.currentDpi == ms.currentDpi && prev.currentReportRateHz == ms.currentReportRateHz &&
                    prev.isOnboardMode == ms.isOnboardMode && prev.hasSlot1Data == ms.hasSlot1Data &&
                    prev.onboardSlot1DefaultIndex == ms.onboardSlot1DefaultIndex &&
                    prev.onboardSlot1ReportRateHz == ms.onboardSlot1ReportRateHz &&
                    std::equal(std::begin(prev.onboardSlot1Dpis), std::end(prev.onboardSlot1Dpis),
                               ms.onboardSlot1Dpis);
                _snap.mouse = std::move(ms);
                if (!_snap.mouse.connected) _confirmFlashVisible = false;
                SyncLiveSlidersFromState();
                NotifyDaemonSync();
                if (_page != Page::Mouse) return;
                if (layoutChanged)
                    RequestPaint();
                else
                    RepaintViewport(0, heroOnly ? kHeroTop + kHeroH + 2 : 10000);
            });
        } else if (refreshKb) {
            KeyboardSnapshot kb = _hub.ReadKeyboardSnapshot(forceKb, !forceKb);
            if (_kbWriteGen.load() != kbGenBefore || _kbSettingGen.load() != kbSetGenBefore ||
                kb.lastError == "键盘总线忙") {
                if (forceKb) PostUi([this] { RefreshFinished(2); });
                continue;
            }
            _shm.WriteKeyboard(kb);
            PostUi([this, kb = std::move(kb), kbGenBefore, kbSetGenBefore, forceKb]() mutable {
                if (forceKb) RefreshFinished(2);
                if (_kbWriteGen.load() != kbGenBefore || _kbSettingGen.load() != kbSetGenBefore ||
                    KeyboardVisualEquals(_snap.keyboard, kb))
                    return;
                _snap.keyboard = std::move(kb);
                SyncLiveSlidersFromState();
                NotifyDaemonSync();
                if (_page == Page::Keyboard || _page == Page::Lighting) RequestPaint();
            });
        }
    }
}

void D2dPanelApp::SyncLiveSlidersFromState() {
    if (_draggingSlider == CID_NONE) {
        _liveBri = _config.mbBrightness;
        _liveRamBri = _config.ramBrightness;
        _liveSpd = _config.mbSpeed;
        _liveKbBri = _config.kbBrightness;
        _liveKbSpd = _config.kbSpeed;
        if (_snap.mouse.connected && _snap.mouse.hasDpi) {
            _pendingDpi = _snap.mouse.currentDpi;
            if (_focusedInput != CID_DPI_CUSTOM_INPUT) _dpiEditText = std::to_string(_pendingDpi);
            const int slot = FindDpiPresetSlot(_pendingDpi);
            if (slot >= 0) _selectedPresetSlot = slot;
        }
        if (_fanDrawerOpen && _selectedFanIndex >= 0 && _selectedFanIndex < (int)_snap.fans.channels.size()) {
            const auto& live = _snap.fans.channels[_selectedFanIndex];
            const int maxF = SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex) ? 80 : 85;
            _liveFanManual = std::clamp(live.effectivePercent, 25, 100);
            _liveCurveStartPct = std::max(25, std::min(90, live.startPercent));
            _liveCurveStartTemp = std::max(20, std::min(60, live.startTempC));
            _liveCurveFullTemp = std::clamp(live.fullTempC, std::max(45, _liveCurveStartTemp + 10), maxF);
        }
    }
}

// =============================================================================
// Input & Command Handlers
// =============================================================================

void D2dPanelApp::ReloadLighting() {
    if (_demo || _closing || !_mbQSignal.Valid()) return;
    {
        std::lock_guard<std::mutex> lk(_mbQMutex);
        _mbQ.push([this, generation = _lightWriteGen.load()] {
            if (_closing) return;
            AppConfig saved = AppConfig::Load();
            if (saved.loadFailed) return;
            PostUi([this, generation, saved = std::move(saved)] { AcceptSavedLighting(saved, generation); });
        });
    }
    SetEvent(_mbQSignal.Get());
}

void D2dPanelApp::AcceptSavedLighting(const AppConfig& saved, uint64_t generation) {
    // A newer panel edit takes priority over an in-flight CLI refresh.
    if (_closing || generation != _lightWriteGen.load()) return;
    _kbCommitPending = false;
    _kbCommitLabel.clear();
    if (_hwnd) KillTimer(_hwnd, kTimerKbCommit);
    _config.lightsEnabled = saved.lightsEnabled;
    _config.mbColorHex = saved.mbColorHex;
    _config.mbMode = saved.mbMode;
    _config.mbBrightness = saved.mbBrightness;
    _config.mbSpeed = saved.mbSpeed;
    _config.ramEnabled = saved.ramEnabled;
    _config.syncRamWithMotherboard = saved.syncRamWithMotherboard;
    _config.ramColorHex = saved.ramColorHex;
    _config.ramMode = saved.ramMode;
    _config.ramBrightness = saved.ramBrightness;
    _config.ramSpeed = saved.ramSpeed;
    _config.syncKbWithMotherboard = saved.syncKbWithMotherboard;
    _config.kbEnabled = saved.kbEnabled;
    _config.kbMode = saved.kbMode;
    _config.kbColorHex = saved.kbColorHex;
    _config.kbBrightness = saved.kbBrightness;
    _config.kbSpeed = saved.kbSpeed;
    if (_focusedInput != CID_LIGHT_HEX_INPUT) _hexEditText = saved.mbColorHex;
    if (_draggingSlider != CID_LIGHT_BRI_SLIDER) _liveBri = saved.mbBrightness;
    if (_draggingSlider != CID_LIGHT_SPD_SLIDER) _liveSpd = saved.mbSpeed;
    if (_draggingSlider != CID_RAM_BRI_SLIDER) _liveRamBri = saved.ramBrightness;
    if (_draggingSlider != CID_KB_BRI_SLIDER && _draggingSlider != CID_LIGHT_KB_BRI_SLIDER)
        _liveKbBri = saved.kbBrightness;
    if (_draggingSlider != CID_KB_SPD_SLIDER) _liveKbSpd = saved.kbSpeed;
    if (saved.mbBrightness > 0) _lastLitBrightness = saved.mbBrightness;
    _confirmLightVisible = false;
    RequestPaint();
}

void D2dPanelApp::QueueConfigSave() {
    _config.Normalize();
    if (_demo) return;
    {
        std::lock_guard<std::mutex> lk(_mbQMutex);
        _pendingConfig = _config;
    }
    SetEvent(_mbQSignal.Get());
}

void D2dPanelApp::SendLighting(const LightingRequest& req, const std::string& label, uint64_t gen, uint64_t kbGen) {
    const bool explicitSave = req.saveMotherboardFlash || req.saveKeyboardFlash;
    const ByKeyboardClient::CancelToken cancel =
        explicitSave ? ByKeyboardClient::CancelToken{} : ByKeyboardClient::CancelToken{&_kbLightGen, kbGen};
    auto res = _hub.ApplyLighting(req, cancel);
    if (!explicitSave && _lightWriteGen.load() != gen) return;
    if (!explicitSave && req.touchKb && _kbLightGen.load() != kbGen) return;
    KeyboardSnapshot freshKb;
    bool hasFreshKb = false;
    if (res.kbAttempted && res.kbOk && _hub.GetLastKeyboardSnapshot(freshKb)) {
        _shm.WriteKeyboard(freshKb);
        NotifyDaemonSync();
        hasFreshKb = true;
        if (req.saveKeyboardFlash && kbGen == _kbLightGen.load()) {
            // Save can overtake a just-queued preview. Retire any older tray
            // target after readback so it cannot overwrite the user's choice.
            _hub.Keyboard().PreviewLighting(ByKeyboardClient::Lighting::FromRequest(req).Preview(),
                                            {&_kbLightGen, kbGen}, &_shm);
        }
    }
    PostUi([this, res = std::move(res), freshKb = std::move(freshKb), hasFreshKb, label, gen,
            flash = explicitSave, kbSave = req.saveKeyboardFlash]() mutable {
        if (kbSave) {
            _kbSaving = false;
            RequestPaint();
        }
        if (!flash && gen != _lightWriteGen.load()) return;
        const bool mbChanged = res.mbAttempted && _snap.motherboardRgb.connected != res.mbOk;
        const bool ramChanged = res.ramAttempted && res.ramOk && !_snap.ramRgb.available;
        bool kbChanged = false;
        if (res.mbAttempted) _snap.motherboardRgb.connected = res.mbOk;
        if (res.ramAttempted && res.ramOk) _snap.ramRgb.available = true;
        if (hasFreshKb) {
            kbChanged = !KeyboardVisualEquals(_snap.keyboard, freshKb);
            _snap.keyboard = std::move(freshKb);
        } else if (res.kbAttempted && res.kbOk) {
            kbChanged = !_snap.keyboard.connected || _snap.keyboard.asleep;
            _snap.keyboard.connected = true;
            _snap.keyboard.asleep = false;
        }
        _footerStatus = Utf8ToWide(res.BuildStatusSummary(label));
        _footerTone = res.AllSucceeded() ? 1 : ((!res.mbAttempted || res.mbOk) ? 2 : 3);
        if ((mbChanged || ramChanged || kbChanged) && (_page == Page::Lighting || _page == Page::Keyboard))
            RequestPaint();
        else
            RepaintFooter();
    });
}

void D2dPanelApp::SaveKeyboardLighting() {
    if (_kbSaving || !CanKbLivePreview()) return;
    auto req = LightingRequest::FromConfig(_config, false, false, false, true);
    req.saveKeyboardFlash = true;
    _kbSaving = true;
    _kbCommitPending = false;
    _kbCommitLabel.clear();
    if (_hwnd) KillTimer(_hwnd, kTimerKbCommit);
    SetStatus("正在写入键盘，灯光会暂时熄灭…", 0);
    {
        std::lock_guard<std::mutex> lk(_mbQMutex);
        const auto gen = ++_lightWriteGen;
        const auto kbGen = ++_kbLightGen;
        ++_kbWriteGen;
        _hasCoalescedKbPreview = false;
        if (_hasCoalescedLight && _coalescedLightReq.touchKb) {
            _coalescedLightReq.touchKb = false;
            _hasCoalescedLight = _coalescedLightReq.touchMb || _coalescedLightReq.touchRam;
        }
        _mbQ.push([this, req = std::move(req), gen, kbGen] { SendLighting(req, "已写入键盘", gen, kbGen); });
    }
    SetEvent(_mbQSignal.Get());
    RequestPaint();
}

void D2dPanelApp::DispatchLighting(bool saveFlash, const std::string& okLabel, bool touchMb, bool touchRam,
                                   bool touchKb, bool commitKb) {
    if (_demo) return;
    auto req = LightingRequest::FromConfig(_config, saveFlash, touchMb, touchRam, touchKb);
    if (touchKb && !saveFlash && !commitKb && CanKbLivePreview()) {
        const auto scene = ByKeyboardClient::Lighting::FromRequest(req).Preview();
        QueueKbRamPreview(scene);
        KillTimer(_hwnd, kTimerKbCommit);
        // Ripple and Reactive need the keyboard's own key events. All other
        // effects stay live, including when the flyout is closed.
        _kbCommitPending = b87::IsDarkIdle(scene.effect);
        _kbCommitLabel = _kbCommitPending ? okLabel : std::string{};
        _kbCommitDue = GetTickCount64() + 560;
        if (!_kbCommitPending || SetTimer(_hwnd, kTimerKbCommit, 560, nullptr)) {
            req.touchKb = false;
            if (!touchMb && !touchRam) {
                SetStatus((_kbCommitPending ? "原生 · " : "实时 · ") + okLabel, 0);
                return;
            }
        }
    }
    if (req.touchKb) {
        _kbCommitPending = false;
        _kbCommitLabel.clear();
        if (_hwnd) KillTimer(_hwnd, kTimerKbCommit);
        ++_kbWriteGen;
    }
    SetStatus(saveFlash ? "正在写入闪存…" : "正在应用灯效…", 0);
    {
        std::lock_guard<std::mutex> lk(_mbQMutex);
        const auto gen = ++_lightWriteGen;
        const auto kbGen = req.touchKb ? ++_kbLightGen : _kbLightGen.load();
        if (req.touchKb) _hasCoalescedKbPreview = false;
        if (saveFlash) {
            // Only the explicitly confirmed board operation crosses this barrier.
            // An unrelated pending keyboard or DIMM update must still run.
            if (_hasCoalescedLight) {
                _coalescedLightReq.touchMb = false;
                _hasCoalescedLight = _coalescedLightReq.touchKb || _coalescedLightReq.touchRam;
            }
            _mbQ.push([this, req = std::move(req), okLabel, gen, kbGen] { SendLighting(req, okLabel, gen, kbGen); });
        } else {
            if (_hasCoalescedLight) {
                req.touchMb |= _coalescedLightReq.touchMb;
                req.touchRam |= _coalescedLightReq.touchRam;
                req.touchKb |= _coalescedLightReq.touchKb;
            }
            _coalescedLightReq = std::move(req);
            _coalescedLightLabel = okLabel;
            _coalescedLightGen = gen;
            _coalescedKbGen = kbGen;
            _hasCoalescedLight = true;
        }
    }
    SetEvent(_mbQSignal.Get());
}

bool D2dPanelApp::CanKbLivePreview() const {
    const auto& kb = _snap.keyboard;
    return !_demo && !_closing && _hwnd && _mbQSignal.Valid() && kb.connected && !kb.isBluetooth &&
           kb.identity.family == KeyboardFamily::IlovbeeB87;
}

void D2dPanelApp::QueueKbRamPreview(const b87::Scene& scene) {
    if (!CanKbLivePreview()) return;
    {
        std::lock_guard<std::mutex> lk(_mbQMutex);
        const auto gen = ++_lightWriteGen;
        ++_kbWriteGen;
        _coalescedKbPreview = {scene, ++_kbLightGen};
        _hasCoalescedKbPreview = true;
        // A queued commit may have been merged with unrelated motherboard work.
        // Remove only its stale keyboard target when a newer preview supersedes it.
        if (_hasCoalescedLight && _coalescedLightReq.touchKb) {
            _coalescedLightReq.touchKb = false;
            _hasCoalescedLight = _coalescedLightReq.touchMb || _coalescedLightReq.touchRam;
        }
        if (_hasCoalescedLight) _coalescedLightGen = gen;
    }
    SetEvent(_mbQSignal.Get());
}

void D2dPanelApp::PreviewKbBrightness(int percent) {
    if (!CanKbLivePreview()) return;
    auto req = LightingRequest::FromConfig(_config, false);
    req.lightsEnabled = req.kbEnabled = percent > 0;
    req.mbBrightness = req.kbBrightness = percent;
    QueueKbRamPreview(ByKeyboardClient::Lighting::FromRequest(req).Preview());
}

void D2dPanelApp::FlushPendingKbCommit() {
    if (!_kbCommitPending || _closing) return;
    const auto now = GetTickCount64();
    if (_draggingSlider == CID_KB_BRI_SLIDER || _draggingSlider == CID_LIGHT_KB_BRI_SLIDER ||
        (_draggingSlider == CID_LIGHT_BRI_SLIDER && _config.syncKbWithMotherboard)) return;
    // A WM_TIMER queued just before SetTimer reset its deadline is stale.
    if (now < _kbCommitDue) {
        SetTimer(_hwnd, kTimerKbCommit, static_cast<UINT>(_kbCommitDue - now), nullptr);
        return;
    }
    std::string label = std::move(_kbCommitLabel);
    DispatchLighting(false, label.empty() ? "键盘灯效已应用" : label, false, false, true, true);
}

void D2dPanelApp::HandOffKbCommitToDaemon() {
    if (!_kbCommitPending) return;
    _kbCommitPending = false;
    const auto req = LightingRequest::FromConfig(_config, false, false, false, true);
    const auto light = ByKeyboardClient::Lighting::FromRequest(req);
    if (!b87::IsDarkIdle(light.Preview().effect)) return;
    const uint32_t epoch = ByKeyboardClient::ReserveEpoch();
    SharedSnapshotShm cur{};
    if (!_closeRequestedByExit && !_closeRequestedByElevate && _shm.ReadCopy(cur)) {
        HWND dh = reinterpret_cast<HWND>((uintptr_t)cur.daemonHwnd);
        DWORD pid = 0;
        wchar_t cls[32]{};
        const bool verifiedDaemon =
            dh && IsWindow(dh) &&
            (!cur.daemonPid || (GetWindowThreadProcessId(dh, &pid) && pid == cur.daemonPid)) &&
            GetClassNameW(dh, cls, 32) > 0 && std::wcscmp(cls, L"CheCore_Daemon_Wnd") == 0;
        if (verifiedDaemon) {
            AppConfig savedCfg = AppConfig::Load();
            if (!savedCfg.loadFailed) {
                const auto saved =
                    ByKeyboardClient::Lighting::FromRequest(LightingRequest::FromConfig(savedCfg, false));
                if (saved.Preview() == light.Preview() && PostMessageW(dh, WM_APP_COMMIT_KB_LIGHT, epoch, 0)) return;
            }
        }
    }
    // Standalone panel, shutdown, failed save or undeliverable message.
    std::string err;
    if (_hub.Keyboard().ApplyLighting(light, false, err, {}, epoch)) {
        KeyboardSnapshot kb;
        if (_hub.GetLastKeyboardSnapshot(kb)) _shm.WriteKeyboard(kb);
    }
}

void D2dPanelApp::ApplyKeyboardSettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, int debounceLevel,
                                        const std::string& label) {
    if (_demo) return;
    SetStatus("正在更新键盘设置…", 0);
    const uint64_t gen = ++_kbSettingGen;
    QueueMouseWrite(
        [this, sleepMinutes, knobLightingMode, winKeyLocked, debounceLevel, label, gen](uint64_t) {
            std::string err;
            bool ok = _hub.SetKeyboardSettings(sleepMinutes, knobLightingMode, winKeyLocked, debounceLevel, err);
            KeyboardSnapshot kb;
            if (!ok || !_hub.GetLastKeyboardSnapshot(kb)) kb = _hub.ReadKeyboardSnapshot(false, false);
            if (kb.lastError != "键盘总线忙") {
                _shm.WriteKeyboard(kb);
                NotifyDaemonSync();
            }
            PostUi([this, ok, err, label, gen, kb = std::move(kb)]() mutable {
                if (_kbSettingGen.load() != gen) return;
                if (kb.lastError != "键盘总线忙") _snap.keyboard = std::move(kb);
                _footerStatus = Utf8ToWide(ok ? label : err.empty() ? "键盘未响应" : err);
                _footerTone = ok ? 1 : 3;
                if (_page == Page::Keyboard)
                    RequestPaint();
                else
                    RepaintFooter();
            });
        },
        false, false);
}

void D2dPanelApp::DispatchFanProfile(const std::string& profile, const std::string& label) {
    QueueFanChange(profile, "风扇 · " + label, std::nullopt);
}

void D2dPanelApp::QueueFanChange(const std::string& profile, const std::string& label,
                                 std::optional<FanChannelConfig> channel) {
    if (_demo) {
        _config.fanProfile = profile;
        if (channel) _config.customChannels[channel->index] = *channel;
        return;
    }
    _pendingFanProfile = profile;
    SetStatus("正在调整风扇…", 0);
    {
        std::lock_guard<std::mutex> lock(_mbQMutex);
        const uint64_t gen = ++_mbWriteGen;
        _mbQ.push([this, profile, label, channel, gen]() {
            std::string err;
            bool ok;
            if (!channel)
                ok = _hub.ApplyFanProfile(profile, nullptr, err);
            else if (channel->customManual)
                ok = _hub.SetSingleFanManual(channel->index, channel->manualPercent, err);
            else
                ok = _hub.SetSingleFanCurve(channel->index, channel->startTempC, channel->fullTempC,
                                            channel->startPercent, err);

            auto snapshot = _hub.ReadMotherboardSnapshot(false);
            _shm.WriteMotherboard(snapshot, ok && channel && channel->customManual);
            PostUi([this, ok, err, profile, label, channel, fans = std::move(snapshot.fans), gen]() mutable {
                // Commit successful commands in bus order. Only the newest command
                // owns the visible state. Failed settings must not be replayed at boot.
                if (ok) {
                    _config.fanProfile = profile;
                    if (channel) _config.customChannels[channel->index] = *channel;
                    QueueConfigSave();
                }
                if (_mbWriteGen.load() != gen) return;
                _pendingFanProfile.clear();
                _snap.fans = std::move(fans);
                if (!_snap.fans.connected) _fanDrawerOpen = false;
                SyncLiveSlidersFromState();
                _footerStatus = Utf8ToWide(ok ? label : err.empty() ? "调整风扇失败" : err);
                _footerTone = ok ? 1 : 3;
                if (_page == Page::Cooling)
                    RequestPaint();
                else
                    RepaintFooter();
            });
        });
    }
    SetEvent(_mbQSignal.Get());
}

void D2dPanelApp::SetSelectedFanMode(bool manual) {
    if (manual && SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex)) return;
    if (_selectedFanIndex < 0 || _selectedFanIndex >= int(_snap.fans.channels.size())) return;
    const auto& cfg = _config.customChannels[_selectedFanIndex];
    _snap.fans.channels[_selectedFanIndex].isAuto = !manual;
    if (manual) {
        _liveFanManual = cfg.manualPercent;
        CommitSingleFanManual();
    } else {
        _liveCurveStartPct = cfg.startPercent;
        _liveCurveStartTemp = cfg.startTempC;
        _liveCurveFullTemp = cfg.fullTempC;
        CommitSingleFanCurve();
    }
}

void D2dPanelApp::CommitSingleFanManual() {
    if (SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex)) return;
    auto channel = _config.customChannels[_selectedFanIndex];
    channel.overrideEnabled = true;
    channel.customManual = true;
    channel.manualPercent = std::clamp(_liveFanManual, 25, 100);
    QueueFanChange("Custom", channel.name + " 定速 " + std::to_string(channel.manualPercent) + "%", channel);
}

void D2dPanelApp::CommitSingleFanCurve() {
    const bool critical = SuperIoFanController::IsCriticalAutonomousOnlyChannel(_selectedFanIndex);
    auto channel = _config.customChannels[_selectedFanIndex];
    channel.overrideEnabled = true;
    channel.customManual = false;
    channel.startPercent = std::clamp(_liveCurveStartPct, 25, 90);
    channel.startTempC = std::clamp(_liveCurveStartTemp, 20, 60);
    channel.fullTempC = std::clamp(_liveCurveFullTemp, std::max(45, channel.startTempC + 10), critical ? 80 : 85);
    _liveCurveFullTemp = channel.fullTempC;
    QueueFanChange("Custom", channel.name + " 硬件曲线", channel);
}

void D2dPanelApp::ApplyTypedHex() {
    std::string norm = AppConfig::NormalizeHex(_hexEditText, "");
    if (norm.empty()) {
        _footerStatus = L"请输入如 #DCEEFF";
        _footerTone = 3;
        RequestPaint();
        return;
    }
    _focusedInput = CID_NONE;
    _confirmLightVisible = false;
    const bool wasOff = !_config.lightsEnabled;
    SelectBoardColor(norm);
    RequestPaint();
    DispatchLighting(false, norm, true, wasOff || _config.syncRamWithMotherboard,
                     wasOff || _config.syncKbWithMotherboard);
}

int D2dPanelApp::FindDpiPresetSlot(int dpi) const {
    if (_config.dpiPresets[_selectedPresetSlot] == dpi) return _selectedPresetSlot;
    for (int slot = static_cast<int>(std::size(_config.dpiPresets)) - 1; slot >= 0; --slot) {
        if (_config.dpiPresets[slot] == dpi) return slot;
    }
    return -1;
}

void D2dPanelApp::ApplyDpi(int dpi) {
    dpi = std::max(100, std::min(25600, ((dpi + 25) / 50) * 50));
    _pendingDpi = dpi;
    _dpiEditText = std::to_string(dpi);
    if (_snap.mouse.connected) {
        _snap.mouse.hasDpi = true;
        _snap.mouse.currentDpi = dpi;
    }
    const int slot = FindDpiPresetSlot(dpi);
    if (slot >= 0) _selectedPresetSlot = slot;
    if (_demo) return;
    SetStatus("应用 " + std::to_string(dpi) + " DPI…", 0);
    QueueMouseWrite(
        [this, dpi](uint64_t gen) {
            std::string err;
            if (_hub.SetMouseDpi(dpi, err)) {
                _shm.WriteMouseSetting(dpi, 0);
                NotifyDaemonSync();
                if (gen == _mouseWriteGen.load()) SetStatus(std::to_string(dpi) + " DPI", 1);
            } else
                FinishMouseWrite(gen, false, err);
        },
        true);
}

void D2dPanelApp::QueueMouseWrite(std::function<void(uint64_t)> fn, bool dpi, bool isMouseWrite) {
    {
        std::lock_guard<std::mutex> lock(_mouseQMutex);
        const uint64_t gen = isMouseWrite ? ++_mouseWriteGen : _mouseWriteGen.load();
        MouseAction action{std::move(fn), gen, dpi};
        // Only adjacent DPI changes may coalesce. A slot write or a mode
        // change must never overtake a pending DPI update.
        if (dpi && !_mouseQ.empty() && _mouseQ.back().dpi)
            _mouseQ.back() = std::move(action);
        else
            _mouseQ.push(std::move(action));
    }
    if (_mouseQSignal.Valid()) SetEvent(_mouseQSignal.Get());
}

void D2dPanelApp::FinishMouseWrite(uint64_t gen, bool ok, const std::string& status) {
    auto mouse = _hub.ReadMouseSnapshot(false);
    _shm.WriteMouse(mouse);
    NotifyDaemonSync();
    PostUi([this, gen, ok, status, mouse = std::move(mouse)]() mutable {
        if (gen != _mouseWriteGen.load()) {
            // A newer edit is already on screen. Reconcile all features once
            // the queue drains instead of replacing it with an older snapshot.
            _mouseRefreshPending = true;
            if (_mouseQSignal.Valid()) SetEvent(_mouseQSignal.Get());
            return;
        }
        _snap.mouse = std::move(mouse);
        SyncLiveSlidersFromState();
        _footerStatus = Utf8ToWide(status.empty() ? "设备未响应" : status);
        _footerTone = ok ? 1 : 3;
        if (_page == Page::Mouse)
            RequestPaint();
        else
            RepaintFooter();
    });
}

void D2dPanelApp::ApplyTypedDpi() {
    int v = std::atoi(_dpiEditText.c_str());
    if (v < 100 || v > 25600) {
        _footerStatus = L"DPI 范围 100–25600";
        _footerTone = 3;
        RepaintFooter();
        return;
    }
    if (!_snap.mouse.connected || !_snap.mouse.hasDpi) {
        SetStatus("鼠标未连接，可先保存预设", 2);
        return;
    }
    _focusedInput = CID_NONE;
    _confirmFlashVisible = false;
    v = ((v + 25) / 50) * 50;
    ApplyDpi(v);
    if (_page == Page::Mouse) RepaintViewport(136, kPresetY + 38 + kFineH);
}

void D2dPanelApp::ApplyReportRate(int hz) {
    _snap.mouse.currentReportRateHz = hz;
    if (_demo) return;
    SetStatus("切换 " + std::to_string(hz) + " Hz…", 0);
    QueueMouseWrite([this, hz](uint64_t gen) {
        std::string err;
        if (!_hub.SetMouseReportRateHz(hz, err)) {
            FinishMouseWrite(gen, false, err);
            return;
        }
        _shm.WriteMouseSetting(0, hz);
        NotifyDaemonSync();
        PostUi([this, hz, gen] {
            _config.preferredReportRateHz = hz;
            QueueConfigSave();
            if (_mouseWriteGen.load() == gen) SetStatus(std::to_string(hz) + " Hz", 1);
        });
    });
}

void D2dPanelApp::ApplyOnboardMode(bool onboard) {
    _snap.mouse.isOnboardMode = onboard;
    if (_demo) return;
    SetStatus(onboard ? "切换板载模式…" : "切换主机模式…", 0);
    QueueMouseWrite([this, onboard](uint64_t gen) {
        std::string err;
        bool ok = _hub.SetMouseOnboardMode(onboard, err);
        FinishMouseWrite(gen, ok, ok ? (onboard ? "板载模式" : "主机模式") : err);
    });
}

void D2dPanelApp::ExecuteFlashSlot1() {
    if (_demo) return;
    const int hz = _snap.mouse.hasReportRate ? _snap.mouse.currentReportRateHz : _config.preferredReportRateHz;
    const int index = std::clamp(_selectedPresetSlot, 0, 4);
    const auto presets = std::to_array(_config.dpiPresets);
    SetStatus("正在写入板载 S1…", 0);
    QueueMouseWrite([this, presets, index, hz](uint64_t gen) {
        std::string err;
        bool ok = _hub.WriteMouseOnboardSlot1(presets.data(), index, hz, err);
        FinishMouseWrite(gen, ok, ok ? "板载 S1 写入校验通过" : err);
    });
}

} // namespace checore
