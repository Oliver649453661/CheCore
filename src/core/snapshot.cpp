#include "core/util.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace checore {

// ---- Shared Memory Snapshot IPC ----

namespace {
void CopyUtf8Bounded(char* dst, size_t cap, std::string_view src) {
    if (!dst || cap == 0) return;
    size_t n = std::min(src.size(), cap - 1);
    if (n < src.size()) {
        while (n > 0 && (static_cast<uint8_t>(src[n]) & 0xC0u) == 0x80u) --n;
    }
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void RecoverAbandonedSeq(SharedSnapshotShm* view) {
    if (!view) return;
    if (InterlockedCompareExchange(&view->seq, 0, 0) & 1) {
        view->mouseConnected = view->kbConnected = view->fansConnected = view->ramAvailable = view->mbRgbConnected = 0;
        MemoryBarrier();
        InterlockedIncrement(&view->seq);
    }
}
// Seqlock readers stay lock-free. A named mutex makes the daemon, both
// panel workers and CLI helpers ONE writer even when their fields differ.
// Never keep this guard across I/O or a hardware call.
class SnapshotWrite {
    HANDLE mutex;
    SharedSnapshotShm* view;

public:
    SnapshotWrite(HANDLE h, SharedSnapshotShm* ptr) : mutex(h), view(nullptr) {
        if (!ptr || !h) return;
        const DWORD wait = WaitForSingleObject(h, 500);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return;
        view = ptr;
        if (!(InterlockedCompareExchange(&view->seq, 0, 0) & 1))
            InterlockedIncrement(&view->seq);
        else {
            // A process died mid-copy. Keep shutdown metadata, but never
            // advertise partially published hardware state as connected.
            view->mouseConnected = view->kbConnected = view->fansConnected = view->ramAvailable = view->mbRgbConnected = 0;
        }
    }
    ~SnapshotWrite() {
        if (view) {
            InterlockedIncrement(&view->seq);
            ReleaseMutex(mutex);
        }
    }
    explicit operator bool() const { return view != nullptr; }
    SnapshotWrite(const SnapshotWrite&) = delete;
    SnapshotWrite& operator=(const SnapshotWrite&) = delete;
};
} // namespace

bool SnapshotShmClient::OpenOrCreate(bool create, const wchar_t* name) {
    Close();
    const std::wstring lockName = std::wstring(name) + L".Writer";
    _writer.Reset(CreateMutexW(nullptr, FALSE, lockName.c_str()));
    if (!_writer.Valid()) return false;
    if (!create) _mapping.Reset(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, name));
    if (!_mapping.Valid()) {
        _mapping.Reset(
            CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedSnapshotShm), name));
    }
    if (!_mapping.Valid()) {
        Close();
        return false;
    }
    _view = static_cast<SharedSnapshotShm*>(
        MapViewOfFile(_mapping.Get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedSnapshotShm)));
    if (!_view) {
        Close();
        return false;
    }
    bool ready = false;
    {
        SnapshotWrite guard(_writer.Get(), _view);
        if (guard) {
            // A fresh pagefile-backed mapping starts zeroed. Never clear a
            // different version that may belong to a running process.
            if (!_view->magic) {
                _view->version = kShmVersion;
                MemoryBarrier();
                _view->magic = kShmMagic;
            }
            ready = _view->magic == kShmMagic && _view->version == kShmVersion;
        }
    }
    if (!ready) Close();
    return ready;
}

bool SnapshotShmClient::OpenReadOnly(const wchar_t* name) {
    Close();
    _mapping.Reset(OpenFileMappingW(FILE_MAP_READ, FALSE, name));
    if (!_mapping.Valid()) return false;
    _view = static_cast<SharedSnapshotShm*>(
        MapViewOfFile(_mapping.Get(), FILE_MAP_READ, 0, 0, sizeof(SharedSnapshotShm)));
    if (!_view) {
        Close();
        return false;
    }
    if (_view->magic != kShmMagic || _view->version != kShmVersion) {
        Close();
        return false;
    }
    return true;
}

void SnapshotShmClient::Close() {
    if (_view) {
        UnmapViewOfFile(_view);
        _view = nullptr;
    }
    _mapping.Reset();
    _writer.Reset();
}

bool SnapshotShmClient::ReadCopy(SharedSnapshotShm& out) const {
    if (!_view) return false;
    for (int i = 0; i < 16; ++i) {
        const LONG before = InterlockedCompareExchange(&_view->seq, 0, 0);
        if (before & 1) {
            SwitchToThread();
            continue;
        }
        std::memcpy(&out, _view, sizeof(out));
        MemoryBarrier();
        if (before == InterlockedCompareExchange(&_view->seq, 0, 0))
            return out.magic == kShmMagic && out.version == kShmVersion;
    }
    // Don't return an unverified memcpy when a writer was preempted.
    if (!_writer.Valid()) return false;
    const auto wait = WaitForSingleObject(_writer.Get(), 20);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) return false;
    if (wait == WAIT_ABANDONED) RecoverAbandonedSeq(_view);
    std::memcpy(&out, _view, sizeof(out));
    ReleaseMutex(_writer.Get());
    return !(out.seq & 1) && out.magic == kShmMagic && out.version == kShmVersion;
}

void SnapshotShmClient::SetDaemon(HWND hwnd, bool admin) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (!guard) return;
    _view->daemonPid = GetCurrentProcessId();
    _view->daemonHwnd = reinterpret_cast<uintptr_t>(hwnd);
    _view->isAdmin = admin;
}

void SnapshotShmClient::SetPanel(HWND hwnd) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (guard) _view->panelHwnd = reinterpret_cast<uintptr_t>(hwnd);
}

void SnapshotShmClient::SetPanelClosedTick(ULONGLONG tick) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (guard) _view->lastPanelClosedTick = tick;
}

void SnapshotShmClient::SetAutoStartState(bool enabled) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (guard) _view->autoStartState = enabled ? 2 : 1;
}

void SnapshotShmClient::WriteMouseSetting(int dpi, int hz) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (!guard) return;
    if (dpi > 0) {
        _view->mouseHasDpi = 1;
        _view->mouseCurrentDpi = dpi;
    }
    if (hz > 0) {
        _view->mouseHasReportRate = 1;
        _view->mouseReportRateHz = hz;
    }
}

void SnapshotShmClient::WriteMouse(const MouseSnapshot& m) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (!guard) return;
    _view->mouseConnected = m.connected ? 1 : 0;
    _view->mouseIsWired = m.isWired ? 1 : 0;
    _view->mouseHasBattery = m.hasBattery ? 1 : 0;
    _view->mouseHasDpi = m.hasDpi ? 1 : 0;
    _view->mouseHasReportRate = m.hasReportRate ? 1 : 0;
    _view->mouseHasOnboard = m.hasOnboardProfiles ? 1 : 0;
    _view->mouseIsOnboardMode = m.isOnboardMode ? 1 : 0;
    _view->mouseOnboardFmt = m.onboardProfileFormat;
    _view->mouseBatteryPct = m.batteryPercent;
    _view->mouseChargingState = (int32_t)m.chargingState;
    _view->mouseCurrentDpi = m.currentDpi;
    _view->mouseReportRateHz = m.currentReportRateHz;
    uint8_t mask = 0;
    for (int hz : m.supportedReportRatesHz) {
        if (hz == 125)
            mask |= 1;
        else if (hz == 250)
            mask |= 2;
        else if (hz == 500)
            mask |= 4;
        else if (hz == 1000)
            mask |= 8;
    }
    _view->mouseRateMask = mask;
    _view->mouseHasSlot1 = m.hasSlot1Data ? 1 : 0;
    _view->mouseFamily = static_cast<uint8_t>(m.identity.family);
    _view->mouseExtension = m.identity.extension;
    for (int i = 0; i < 5; i++) _view->mouseSlot1Dpis[i] = m.onboardSlot1Dpis[i];
    _view->mouseSlot1DefaultIdx = m.onboardSlot1DefaultIndex;
    _view->mouseSlot1RateHz = m.onboardSlot1ReportRateHz;
    CopyUtf8Bounded(_view->mouseName, sizeof(_view->mouseName), m.deviceName);
    CopyUtf8Bounded(_view->mouseProto, sizeof(_view->mouseProto), m.protocolVersion);
}

void SnapshotShmClient::WriteKeyboard(const KeyboardSnapshot& kb) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (!guard) return;
    _view->kbConnected = kb.connected ? 1 : 0;
    _view->kbReceiverPresent = kb.receiverPresent ? 1 : 0;
    _view->kbAsleep = kb.asleep ? 1 : 0;
    _view->kbIsWired = kb.isWired ? 1 : 0;
    _view->kbIsBluetooth = kb.isBluetooth ? 1 : 0;
    _view->kbHasBattery = kb.hasBattery ? 1 : 0;
    _view->kbHasLighting = kb.hasLighting ? 1 : 0;
    _view->kbHasSettings = kb.hasSettings ? 1 : 0;
    _view->kbFamily = static_cast<uint8_t>(kb.identity.family);
    _view->kbFinish = static_cast<uint8_t>(kb.identity.finish);
    _view->kbWinKeyLocked = kb.winKeyLocked ? 1 : 0;
    _view->kbKnobLightingMode = kb.knobLightingMode ? 1 : 0;
    _view->kbBatteryPct = kb.batteryPercent;
    _view->kbChargingState = static_cast<int32_t>(kb.chargingState);
    _view->kbEffectId = kb.effectId;
    _view->kbBrightness = kb.brightness;
    _view->kbSpeed = kb.speed;
    _view->kbColorSlot = kb.colorSlot;
    _view->kbSleepMinutes = kb.sleepMinutes;
    _view->kbOsMode = kb.osMode;
    _view->kbDebounceLevel = kb.debounceLevel;
    CopyUtf8Bounded(_view->kbName, sizeof(_view->kbName), kb.deviceName);
    CopyUtf8Bounded(_view->kbColorHex, sizeof(_view->kbColorHex), kb.activeColorHex);
    CopyUtf8Bounded(_view->kbFwVer, sizeof(_view->kbFwVer), kb.identity.firmwareVersion);
}

void SnapshotShmClient::WriteMotherboard(const SystemSnapshot& s, bool fanManualOverride) {
    SnapshotWrite guard(_writer.Get(), _view);
    if (!guard) return;
    _view->isAdmin = s.isAdmin ? 1 : 0;
    _view->mbRgbConnected = s.motherboardRgb.connected ? 1 : 0;
    _view->fansConnected = s.fans.connected ? 1 : 0;
    _view->fansHasBaseline = s.fans.hasTrustedBiosBaseline ? 1 : 0;
    _view->ramAvailable = s.ramRgb.available ? 1 : 0;
    _view->ramDimmCount = (uint8_t)std::min<size_t>(s.ramRgb.dimms.size(), 8);
    bool anyManual = fanManualOverride;
    if (s.fans.connected && !s.fans.channels.empty()) {
        for (const auto& c : s.fans.channels) {
            if (!c.isAuto) {
                anyManual = true;
                break;
            }
        }
        _view->fanManualOverrideActive = anyManual ? 1 : 0;
    } else if (fanManualOverride) {
        _view->fanManualOverrideActive = 1;
    }
    _view->cpuTempC = s.fans.cpuTempC;
    _view->sysTempC = s.fans.systemTempC;
    _view->vrmTempC = s.fans.vrmTempC;
    _view->pchTempC = s.fans.pchTempC;
    for (int i = 0; i < 6; i++) {
        if (i < (int)s.fans.channels.size()) {
            const auto& c = s.fans.channels[i];
            _view->fans[i].rpm = c.rpm;
            _view->fans[i].effectivePercent = c.effectivePercent;
            _view->fans[i].startTempC = c.startTempC;
            _view->fans[i].fullTempC = c.fullTempC;
            _view->fans[i].startPercent = c.startPercent;
            _view->fans[i].isAuto = c.isAuto ? 1 : 0;
            _view->fans[i].hasExtraVectors = c.hasExtraVectors ? 1 : 0;
            _view->fans[i].manualAllowed = c.manualAllowed ? 1 : 0;
            _view->fans[i].isPresent = c.isPresent ? 1 : 0;
        } else {
            _view->fans[i] = {};
        }
    }
    CopyUtf8Bounded(_view->ramSummary, sizeof(_view->ramSummary), s.ramRgb.summary);
    CopyUtf8Bounded(_view->mbChipName, sizeof(_view->mbChipName), s.fans.chipName);
}

void SnapshotShmClient::DecodeMouse(const SharedSnapshotShm& c, MouseSnapshot& mouse) {
    mouse.connected = c.mouseConnected != 0;
    mouse.isWired = c.mouseIsWired != 0;
    mouse.hasBattery = c.mouseHasBattery != 0;
    mouse.hasDpi = c.mouseHasDpi != 0;
    mouse.hasReportRate = c.mouseHasReportRate != 0;
    mouse.hasOnboardProfiles = c.mouseHasOnboard != 0;
    mouse.isOnboardMode = c.mouseIsOnboardMode != 0;
    mouse.onboardProfileFormat = c.mouseOnboardFmt;
    mouse.batteryPercent = c.mouseBatteryPct;
    mouse.chargingState = (ChargingState)c.mouseChargingState;
    mouse.currentDpi = c.mouseCurrentDpi;
    mouse.currentReportRateHz = c.mouseReportRateHz;
    mouse.supportedReportRatesHz.clear();
    if (c.mouseRateMask & 1) mouse.supportedReportRatesHz.push_back(125);
    if (c.mouseRateMask & 2) mouse.supportedReportRatesHz.push_back(250);
    if (c.mouseRateMask & 4) mouse.supportedReportRatesHz.push_back(500);
    if (c.mouseRateMask & 8) mouse.supportedReportRatesHz.push_back(1000);
    mouse.hasSlot1Data = c.mouseHasSlot1 != 0;
    mouse.identity = {};
    if (mouse.connected && c.mouseFamily == static_cast<uint8_t>(MouseFamily::ProXSuperlight))
        mouse.identity = {MouseFamily::ProXSuperlight, c.mouseExtension};
    for (int i = 0; i < 5; i++) mouse.onboardSlot1Dpis[i] = c.mouseSlot1Dpis[i];
    mouse.onboardSlot1DefaultIndex = c.mouseSlot1DefaultIdx;
    mouse.onboardSlot1ReportRateHz = c.mouseSlot1RateHz;
    mouse.deviceName.assign(c.mouseName, strnlen(c.mouseName, sizeof(c.mouseName)));
    mouse.protocolVersion.assign(c.mouseProto, strnlen(c.mouseProto, sizeof(c.mouseProto)));
}

void SnapshotShmClient::DecodeKeyboard(const SharedSnapshotShm& c, KeyboardSnapshot& kb) {
    kb.connected = c.kbConnected != 0;
    kb.receiverPresent = c.kbReceiverPresent != 0;
    kb.asleep = c.kbAsleep != 0;
    kb.isWired = c.kbIsWired != 0;
    kb.isBluetooth = c.kbIsBluetooth != 0;
    kb.hasBattery = c.kbHasBattery != 0;
    kb.hasLighting = c.kbHasLighting != 0;
    kb.hasSettings = c.kbHasSettings != 0;
    kb.identity = {};
    if ((kb.connected || kb.asleep) && c.kbFamily == static_cast<uint8_t>(KeyboardFamily::IlovbeeB87)) {
        kb.identity.family = KeyboardFamily::IlovbeeB87;
        kb.identity.finish = c.kbFinish == static_cast<uint8_t>(KeyboardFinish::BeeForest)
                                 ? KeyboardFinish::BeeForest
                                 : KeyboardFinish::Unknown;
    }
    kb.identity.firmwareVersion.assign(c.kbFwVer, strnlen(c.kbFwVer, sizeof(c.kbFwVer)));
    kb.winKeyLocked = c.kbWinKeyLocked != 0;
    kb.knobLightingMode = c.kbKnobLightingMode != 0;
    kb.batteryPercent = c.kbBatteryPct;
    kb.chargingState = static_cast<ChargingState>(c.kbChargingState);
    kb.effectId = c.kbEffectId;
    kb.brightness = c.kbBrightness;
    kb.speed = c.kbSpeed;
    kb.colorSlot = c.kbColorSlot;
    kb.sleepMinutes = c.kbSleepMinutes;
    kb.osMode = c.kbOsMode;
    kb.debounceLevel = (c.kbDebounceLevel >= 1 && c.kbDebounceLevel <= 8) ? c.kbDebounceLevel : 4;
    kb.deviceName.assign(c.kbName, strnlen(c.kbName, sizeof(c.kbName)));
    if (kb.deviceName.empty()) kb.deviceName = "未检测到兼容键盘";
    kb.activeColorHex.assign(c.kbColorHex, strnlen(c.kbColorHex, sizeof(c.kbColorHex)));
}

bool SnapshotShmClient::ReadIntoSnapshot(SystemSnapshot& s) const {
    SharedSnapshotShm c{};
    if (!ReadCopy(c)) return false;
    s.isAdmin = IsAdministrator();
    DecodeMouse(c, s.mouse);
    DecodeKeyboard(c, s.keyboard);
    s.motherboardRgb.connected = c.mbRgbConnected != 0;
    s.fans.connected = c.fansConnected != 0;
    s.fans.hasTrustedBiosBaseline = c.fansHasBaseline != 0;
    s.fans.cpuTempC = c.cpuTempC;
    s.fans.systemTempC = c.sysTempC;
    s.fans.vrmTempC = c.vrmTempC;
    s.fans.pchTempC = c.pchTempC;
    s.fans.chipName.assign(c.mbChipName, strnlen(c.mbChipName, sizeof(c.mbChipName)));
    s.fans.channels.clear();
    if (s.fans.connected) {
        const char* names[6] = {"CPU", "System 1", "System 2", "System 3", "CPU OPT", "Pump"};
        s.fans.channels.reserve(6);
        for (int i = 0; i < 6; i++) {
            FanChannelSnapshot fc;
            fc.index = i;
            fc.name = names[i];
            fc.rpm = c.fans[i].rpm;
            fc.effectivePercent = c.fans[i].effectivePercent;
            fc.startTempC = c.fans[i].startTempC;
            fc.fullTempC = c.fans[i].fullTempC;
            fc.startPercent = c.fans[i].startPercent;
            fc.isAuto = c.fans[i].isAuto != 0;
            fc.hasExtraVectors = c.fans[i].hasExtraVectors != 0;
            fc.manualAllowed = c.fans[i].manualAllowed != 0;
            fc.isPresent = c.fans[i].isPresent != 0;
            s.fans.channels.push_back(fc);
        }
    }
    s.ramRgb.available = c.ramAvailable != 0;
    s.ramRgb.summary.assign(c.ramSummary, strnlen(c.ramSummary, sizeof(c.ramSummary)));
    s.ramRgb.dimms.resize(std::min<int>(c.ramDimmCount, 8));
    return true;
}

} // namespace checore
