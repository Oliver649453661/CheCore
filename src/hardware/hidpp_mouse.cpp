#include "hardware/hidpp_mouse.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace checore {

namespace {
// Cross-process HID++ bus lock so TrayDaemon, --panel & CLI helpers never interleave packets on the same receiver
struct ScopedMouseBusLock {
    HANDLE mtx = nullptr;
    bool owned = false;
    bool abandoned = false;
    explicit ScopedMouseBusLock(DWORD timeoutMs = 2000) {
        mtx = CreateMutexW(nullptr, FALSE, L"Local\\CheCore_Mouse_Hid_Mutex");
        if (mtx) {
            DWORD wr = WaitForSingleObject(mtx, timeoutMs);
            owned = (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED);
            abandoned = (wr == WAIT_ABANDONED);
        }
    }
    ~ScopedMouseBusLock() {
        if (mtx) {
            if (owned) ReleaseMutex(mtx);
            CloseHandle(mtx);
        }
    }
    ScopedMouseBusLock(const ScopedMouseBusLock&) = delete;
    ScopedMouseBusLock& operator=(const ScopedMouseBusLock&) = delete;
};
} // namespace

uint16_t HidppClient::Crc16Ccitt(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)(data[i] << 8);
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x8000) crc = (uint16_t)((crc << 1) ^ 0x1021);
            else crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void HidppClient::InvalidateConnectionLocked() {
    _cachedHandle.Reset();
    _batchVerified = false;
    _batchFailures = 0;
    _cachedPath.clear();
    _cachedPid = 0;
    _cachedDevIdx = 0;
    _cachedIdentity = {};
    _cachedName.clear();
    _cachedProtoVer.clear();
    _featureMap.clear();
    _hasDpiRangeCache = false;
    _hasRatesCache = false;
    _cachedSupportedRates.clear();
    _hasOnboardDescCache = false;
    _hasSlot1Cache = false;
    _hasOnboardModeCache = false;
    _hasActiveSlotCache = false;
    _cachedActiveSlot = 0;
}

bool HidppClient::CommandLocked(HANDLE h, uint8_t devIdx, uint8_t featIdx, uint8_t fnId,
                                const uint8_t* args, size_t argLen, uint8_t resp[20], DWORD timeoutMs,
                                bool* outTimedOut) {
    if (outTimedOut) *outTimedOut = false;
    uint8_t req[20] = {};
    req[0] = REPORT_LONG;
    req[1] = devIdx;
    req[2] = featIdx;
    req[3] = (uint8_t)(((fnId & 0x0F) << 4) | (SW_ID & 0x0F));
    if (args && argLen > 0) {
        size_t take = std::min<size_t>(argLen, 16);
        std::memcpy(req + 4, args, take);
    }

    if (!hid::WriteReport(h, req, 20, timeoutMs))
        return false;

    ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (true) {
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            if (outTimedOut) *outTimedOut = true;
            break;
        }
        DWORD rem = (DWORD)(deadline - now);
        uint8_t buf[20] = {};
        DWORD rd = 0;
        if (!hid::ReadReport(h, buf, 20, rem, &rd)) {
            if (outTimedOut) *outTimedOut = true;
            return false;
        }
        if (buf[0] == REPORT_LONG) {
            if (rd != 20) continue;
        } else if (buf[0] == 0x10) {
            if (rd < 7) continue;
        } else {
            continue;
        }
        if (buf[1] != devIdx) continue;
        if (buf[2] == featIdx && buf[3] == req[3]) {
            std::memcpy(resp, buf, 20);
            return true;
        }
        if (buf[2] == 0xFF && buf[3] == featIdx && buf[4] == req[3])
            return false; // HID++ 2.0 error packet
        if (buf[0] == 0x10 && buf[2] == 0x8F)
            return false; // HID++ 1.0 error packet (offline slot — fail fast in <2ms!)
    }
    return false;
}

HANDLE HidppClient::EnsureConnectedLocked() {
    const uint8_t pingArgs[3] = { 0x00, 0x00, 0x5A };
    if (_cachedHandle.Valid() && !_cachedPath.empty()) {
        // Reuse persistent handle directly (zero pre-Ping RF round-trip!); callers auto-reconnect if a live command fails.
        return _cachedHandle.Get();
    } else if (!_cachedPath.empty()) {
        UniqueHandle h = hid::OpenOverlapped(_cachedPath);
        if (h.Valid()) {
            uint8_t ping[20] = {};
            if (CommandLocked(h.Get(), _cachedDevIdx, 0, 1, pingArgs, 3, ping, 120) &&
                ping[2] == 0x00 && ping[6] == 0x5A) {
                _cachedHandle = std::move(h);
                return _cachedHandle.Get();
            }
        }
        InvalidateConnectionLocked();
    }

    auto devices = hid::EnumerateLogitechHidppLongDevices();
    for (const auto& dev : devices) {
        UniqueHandle h = hid::OpenOverlapped(dev.path);
        if (!h.Valid()) continue;

        bool looksLikeReceiver = ((dev.productId & 0xFF00) == 0xC500);
        const uint8_t rcvOrder[7] = { 1, 2, 3, 4, 5, 6, 0xFF };
        const uint8_t wiredOrder[7] = { 0xFF, 1, 2, 3, 4, 5, 6 };
        const uint8_t* indices = looksLikeReceiver ? rcvOrder : wiredOrder;

        // Give a sleeping PRO X one last chance on the primary slot without
        // extending the original offline budget. The other slots are still
        // checked. Non-C547 receivers keep their original timings.
        const bool proX = dev.productId == 0xC547;
        const auto deadline = GetTickCount64() + 880;
        for (int i = 0; i < (proX ? 8 : 7); ++i) {
            const uint8_t idx = indices[i == 7 ? 0 : i];
            uint8_t ping[20] = {};
            auto probe = [&](DWORD budget) {
                if (proX) {
                    const auto now = GetTickCount64();
                    if (now >= deadline) return false;
                    budget = std::min<DWORD>(budget, DWORD(deadline - now));
                }
                return CommandLocked(h.Get(), idx, 0, 1, pingArgs, 3, ping, budget) &&
                       ping[2] == 0 && ping[6] == 0x5A;
            };
            const bool found = i == 0 ? (probe(proX ? 150 : 220) || probe(proX ? 260 : 360))
                                      : probe(i == 7 ? 200 : proX ? 35 : 65);
            if (!found) continue;

            const uint8_t dpiReq[2] = { 0x22, 0x01 };
            uint8_t dpiQ[20] = {};
            if (!CommandLocked(h.Get(), idx, 0, 0, dpiReq, 2, dpiQ)) continue;
            if (dpiQ[4] == 0) continue;

            _cachedPath = dev.path;
            _cachedPid = dev.productId;
            _cachedDevIdx = idx;
            char ver[16];
            std::snprintf(ver, sizeof(ver), "%u.%u", (unsigned)ping[4], (unsigned)ping[5]);
            _cachedProtoVer = ver;
            _featureMap.clear();
            _featureMap[FEAT_ADJUSTABLE_DPI] = dpiQ[4];
            _cachedIdentity = ReadIdentityLocked(h.Get(), idx);
            // A known model takes two metadata requests instead of the three
            // needed to fetch the generic name. No extra packets on warm polls.
            _cachedName = _cachedIdentity.family == MouseFamily::ProXSuperlight
                              ? "PRO X SUPERLIGHT"
                              : ReadDeviceNameLocked(h.Get(), idx);
            _cachedHandle = std::move(h);
            return _cachedHandle.Get();
        }
    }
    return nullptr;
}

uint8_t HidppClient::GetFeatureLocked(HANDLE h, uint16_t featureId) {
    auto it = _featureMap.find(featureId);
    if (it != _featureMap.end()) return it->second;

    uint8_t args[2] = {(uint8_t)(featureId >> 8), (uint8_t)(featureId & 0xFF)};
    uint8_t resp[20] = {};
    // Cache explicit "not supported" responses, never a transient radio timeout.
    if (!CommandLocked(h, _cachedDevIdx, 0, 0, args, 2, resp) || resp[2] != 0) return 0;
    _featureMap[featureId] = resp[4];
    return resp[4];
}

MouseIdentity HidppClient::DecodeIdentity(uint8_t version, std::span<const uint8_t> payload) {
    // HID++ 0x0003 fn0, bytes 7..12 hold big-endian transport PIDs.
    // Do not retain or expose the unit ID or query a serial number.
    if (version < 1 || payload.size() < 13 || (payload[6] & 0x0c) != 0x0c) return {};
    auto pid = [&](size_t i) { return (uint16_t(payload[i]) << 8) | payload[i + 1]; };
    if (!((pid(7) == 0x4093 && pid(9) == 0xC094) || (pid(7) == 0xC094 && pid(9) == 0x4093))) return {};
    const uint8_t ext = version >= 2 && payload.size() >= 14 ? payload[13] : 0xff;
    return {MouseFamily::ProXSuperlight, ext};
}

MouseIdentity HidppClient::ReadIdentityLocked(HANDLE h, uint8_t index) {
    // Restrict probing to known candidate interfaces. Neither PID by itself
    // is evidence for a specific shell finish.
    if (_cachedPid != 0xC547 && _cachedPid != 0xC094) return {};
    constexpr uint8_t feature[] = {uint8_t(FEAT_DEVICE_INFO >> 8), uint8_t(FEAT_DEVICE_INFO)};
    uint8_t root[20]{}, response[20]{};
    if (!CommandLocked(h, index, 0, 0, feature, sizeof(feature), root) || !root[4] || !root[6]) return {};
    if (!CommandLocked(h, index, root[4], 0, nullptr, 0, response) || response[0] != REPORT_LONG) return {};
    return DecodeIdentity(root[6], std::span(response).subspan(4));
}

std::string HidppClient::ReadDeviceNameLocked(HANDLE h, uint8_t devIdx) {
    uint8_t fName = GetFeatureLocked(h, FEAT_DEVICE_NAME);
    if (fName == 0) return "Logitech Mouse";

    uint8_t rLen[20] = {};
    if (!CommandLocked(h, devIdx, fName, 0, nullptr, 0, rLen) || rLen[4] == 0)
        return "Logitech Mouse";

    int len = rLen[4];
    std::string out;
    out.reserve((size_t)len);
    bool done = false;
    for (int off = 0; off < len && !done; off += 16) {
        uint8_t a = (uint8_t)off;
        uint8_t chunk[20] = {};
        if (!CommandLocked(h, devIdx, fName, 1, &a, 1, chunk)) break;
        int take = std::min(16, len - off);
        for (int j = 0; j < take; j++) {
            char c = (char)chunk[4 + j];
            if (c == '\0') { done = true; break; }
            out.push_back(c);
        }
    }
    out = TrimAscii(out);
    return out.empty() ? "Logitech Mouse" : out;
}

static int EstimatePercentFromVoltage(int mv) {
    if (mv >= 4186) return 100;
    if (mv <= 3500) return 0;
    return std::max(0, std::min(100, (mv - 3500) * 100 / (4186 - 3500)));
}

bool HidppClient::ReadLiveBatchLocked(HANDLE h, uint8_t (&replies)[4][20]) {
    // The PRO X receiver accepts independent reads back-to-back. Other receivers
    // and every write use the normal request/reply path. No reading is skipped
    // or reused from a previous poll. All four replies must match this device,
    // feature and function, in any order, or the entire poll falls back.
    if (_cachedPid != 0xC547 || _cachedDevIdx == 0xff) return false;
    if ((!_batchVerified && _batchFailures >= 1) || _batchFailures >= 3) return false;
    const uint8_t features[] = {GetFeatureLocked(h, FEAT_UNIFIED_BATTERY), GetFeatureLocked(h, FEAT_ADJUSTABLE_DPI),
                                GetFeatureLocked(h, FEAT_REPORT_RATE), GetFeatureLocked(h, FEAT_ONBOARD_PROFILES)};
    for (auto f : features)
        if (!f) return false;
    // A distinct software ID keeps delayed batch replies out of CommandLocked.
    constexpr uint8_t functions[] = {0x1D, 0x2D, 0x1D, 0x2D};
    ++_batchFailures;
    for (int i = 0; i < 4; ++i) {
        const uint8_t req[20] = {REPORT_LONG, _cachedDevIdx, features[i], functions[i]};
        if (!hid::WriteReport(h, req, sizeof(req), 120)) return false;
    }
    const auto deadline = GetTickCount64() + 120;
    unsigned pending = 15;
    while (pending) {
        const auto now = GetTickCount64();
        uint8_t packet[20]{};
        DWORD rd = 0;
        if (now >= deadline || !hid::ReadReport(h, packet, sizeof(packet), DWORD(deadline - now), &rd)) return false;
        if (packet[1] != _cachedDevIdx) continue;
        if ((packet[0] == REPORT_LONG && rd == 20 && packet[2] == 0xff) ||
            (packet[0] == 0x10 && rd >= 7 && packet[2] == 0x8f))
            return false;
        if (packet[0] != REPORT_LONG || rd != 20) continue;
        for (int i = 0; i < 4; ++i) {
            if (packet[2] != features[i] || packet[3] != functions[i] || !(pending & (1u << i))) continue;
            std::memcpy(replies[i], packet, sizeof(packet));
            pending &= ~(1u << i);
            break;
        }
    }
    if (replies[0][4] > 100 || !(replies[1][5] || replies[1][6]) || !replies[2][4] ||
        (replies[3][4] != 1 && replies[3][4] != 2))
        return false;
    _batchVerified = true;
    _batchFailures = 0;
    return true;
}

bool HidppClient::ReadBatteryLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live) {
    uint8_t resp[20] = {};
    bool timedOut = false;
    uint8_t fUnified = GetFeatureLocked(h, FEAT_UNIFIED_BATTERY);
    if (live || (fUnified != 0 && CommandLocked(h, _cachedDevIdx, fUnified, 1, nullptr, 0, resp, 200, &timedOut))) {
        if (live) std::memcpy(resp, live, sizeof(resp));
        snap.hasBattery = true;
        snap.batteryPercent = std::max(0, std::min(100, (int)resp[4]));
        snap.chargingState = (resp[6] <= 4) ? (ChargingState)resp[6] : ChargingState::Unknown;
        return true;
    }
    if (timedOut) return false; // Mouse is asleep — skip probing unsupported legacy battery features

    uint8_t fBat = GetFeatureLocked(h, FEAT_BATTERY_STATUS);
    if (fBat != 0 && CommandLocked(h, _cachedDevIdx, fBat, 0, nullptr, 0, resp, 200, &timedOut)) {
        snap.hasBattery = true;
        snap.batteryPercent = std::max(0, std::min(100, (int)resp[4]));
        snap.chargingState = (resp[6] == 1 || resp[6] == 2) ? ChargingState::Recharging
                           : (resp[6] == 3 ? ChargingState::Full : ChargingState::Discharging);
        return true;
    }
    if (timedOut) return false;

    uint8_t fVolt = GetFeatureLocked(h, FEAT_BATTERY_VOLTAGE);
    if (fVolt != 0 && CommandLocked(h, _cachedDevIdx, fVolt, 0, nullptr, 0, resp)) {
        int mv = (resp[4] << 8) | resp[5];
        snap.hasBattery = true;
        snap.batteryPercent = EstimatePercentFromVoltage(mv);
        snap.chargingState = ((resp[6] & 0x80) != 0) ? ChargingState::Recharging : ChargingState::Discharging;
        return true;
    }
    return false;
}

void HidppClient::ReadDpiLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live) {
    uint8_t fDpi = GetFeatureLocked(h, FEAT_ADJUSTABLE_DPI);
    if (fDpi == 0) return;

    uint8_t zero = 0x00;
    if (!_hasDpiRangeCache) {
        uint8_t list[20] = {};
        if (CommandLocked(h, _cachedDevIdx, fDpi, 1, &zero, 1, list)) {
            int minDpi = (list[5] << 8) | list[6];
            int stepRaw = (list[7] << 8) | list[8];
            int maxDpi = (list[9] << 8) | list[10];
            if (minDpi > 0 && (stepRaw & 0xE000) == 0xE000 && maxDpi >= minDpi) {
                _cachedMinDpi = minDpi;
                _cachedDpiStep = stepRaw & 0x1FFF;
                _cachedMaxDpi = maxDpi;
                _hasDpiRangeCache = true;
            }
        }
    }
    if (_hasDpiRangeCache) {
        snap.minDpi = _cachedMinDpi;
        snap.dpiStep = _cachedDpiStep;
        snap.maxDpi = _cachedMaxDpi;
    }

    uint8_t cur[20] = {};
    if (live || CommandLocked(h, _cachedDevIdx, fDpi, 2, &zero, 1, cur)) {
        if (live) std::memcpy(cur, live, sizeof(cur));
        snap.hasDpi = true;
        snap.currentDpi = (cur[5] << 8) | cur[6];
        snap.defaultDpi = (cur[7] << 8) | cur[8];
    }
}

void HidppClient::ReadReportRateLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live) {
    uint8_t fRr = GetFeatureLocked(h, FEAT_REPORT_RATE);
    if (fRr == 0) return;

    if (!_hasRatesCache) {
        uint8_t list[20] = {};
        if (CommandLocked(h, _cachedDevIdx, fRr, 0, nullptr, 0, list)) {
            _cachedSupportedRates.clear();
            uint8_t mask = list[4];
            if (mask & 0x80) _cachedSupportedRates.push_back(125);
            if (mask & 0x08) _cachedSupportedRates.push_back(250);
            if (mask & 0x02) _cachedSupportedRates.push_back(500);
            if (mask & 0x01) _cachedSupportedRates.push_back(1000);
            _hasRatesCache = true;
        }
    }
    if (_hasRatesCache) snap.supportedReportRatesHz = _cachedSupportedRates;

    uint8_t cur[20] = {};
    if (live || (CommandLocked(h, _cachedDevIdx, fRr, 1, nullptr, 0, cur) && cur[4] > 0)) {
        if (live) std::memcpy(cur, live, sizeof(cur));
        snap.hasReportRate = true;
        snap.currentReportRateHz = 1000 / cur[4];
    }
}

bool HidppClient::ReadSectorLocked(HANDLE h, uint8_t fOb, uint16_t sectorId, int sectorSize, std::vector<uint8_t>& out) {
    out.assign((size_t)sectorSize, 0);
    uint8_t secHi = (uint8_t)((sectorId >> 8) & 0xFF);
    uint8_t secLo = (uint8_t)(sectorId & 0xFF);

    int alignedEnd = (sectorSize / 16) * 16;
    for (int off = 0; off < alignedEnd; off += 16) {
        uint8_t args[4] = { secHi, secLo, (uint8_t)(off >> 8), (uint8_t)(off & 0xFF) };
        uint8_t r[20] = {};
        if (!CommandLocked(h, _cachedDevIdx, fOb, 5, args, 4, r)) return false;
        std::memcpy(out.data() + off, r + 4, 16);
    }

    if (alignedEnd < sectorSize) {
        int lastOff = sectorSize - 16;
        uint8_t args[4] = { secHi, secLo, (uint8_t)(lastOff >> 8), (uint8_t)(lastOff & 0xFF) };
        uint8_t rLast[20] = {};
        if (!CommandLocked(h, _cachedDevIdx, fOb, 5, args, 4, rLast)) return false;
        std::memcpy(out.data() + lastOff, rLast + 4, 16);
    }
    return true;
}

void HidppClient::ReadOnboardInfoLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live) {
    uint8_t fOb = GetFeatureLocked(h, FEAT_ONBOARD_PROFILES);
    if (fOb == 0) return;

    if (!_hasOnboardDescCache) {
        uint8_t desc[20] = {};
        if (!CommandLocked(h, _cachedDevIdx, fOb, 0, nullptr, 0, desc)) return;
        _cachedObFmt = desc[5];
        _cachedObCount = desc[7];
        _cachedObSectorSize = (desc[11] << 8) | desc[12];
        _hasOnboardDescCache = true;
    }

    snap.hasOnboardProfiles = true;
    snap.onboardProfileFormat = _cachedObFmt;
    snap.onboardProfileCount = _cachedObCount;
    snap.onboardSectorSize = _cachedObSectorSize;

    uint8_t r[20] = {};
    if (live || CommandLocked(h, _cachedDevIdx, fOb, 2, nullptr, 0, r)) {
        if (live) std::memcpy(r, live, sizeof(r));
        snap.isOnboardMode = (r[4] == 1);
        _cachedOnboardMode = snap.isOnboardMode;
        _hasOnboardModeCache = true;
    }

    if (!snap.isOnboardMode) {
        _cachedActiveSlot = 0;
        _hasActiveSlotCache = true;
    } else if (!_hasActiveSlotCache) {
        uint8_t curProf[20] = {};
        if (CommandLocked(h, _cachedDevIdx, fOb, 4, nullptr, 0, curProf)) {
            int active = (curProf[4] << 8) | curProf[5];
            _cachedActiveSlot = (active >= 1 && active <= 5) ? active : 0;
        }
        _hasActiveSlotCache = true;
    }
    snap.currentProfileSlot = _cachedActiveSlot;

    // Slot-1 flash header (bytes 0..15) holds report rate, default index & all 5 DPIs:
    // Reading just 1 packet (offset 0x0000, 16 bytes) instead of all 16 sector packets cuts RF latency 16x!
    if (!_hasSlot1Cache && _cachedObFmt == 0x04 && (_cachedObSectorSize == 255 || _cachedObSectorSize == 256)) {
        uint8_t hdrArgs[4] = { 0x00, 0x01, 0x00, 0x00 };
        uint8_t hdr[20] = {};
        if (CommandLocked(h, _cachedDevIdx, fOb, 5, hdrArgs, 4, hdr)) {
            _cachedSlot1RateHz = (hdr[4] > 0) ? (1000 / hdr[4]) : 0;
            _cachedSlot1DefaultIdx = std::clamp<int>(hdr[5], 0, 4);
            for (int i = 0; i < 5; i++)
                _cachedSlot1Dpis[i] = hdr[7 + i * 2] | (hdr[8 + i * 2] << 8);
            _hasSlot1Cache = true;
        }
    }
    if (_hasSlot1Cache) {
        snap.onboardSlot1ReportRateHz = _cachedSlot1RateHz;
        snap.onboardSlot1DefaultIndex = _cachedSlot1DefaultIdx;
        for (int i = 0; i < 5; i++) snap.onboardSlot1Dpis[i] = _cachedSlot1Dpis[i];
        snap.hasSlot1Data = true;
    }
}

MouseSnapshot HidppClient::ReadSnapshot(bool forceRescan) {
    std::lock_guard<std::mutex> lk(_sync);
    ScopedMouseBusLock busLock(2000);
    if (!busLock.owned) {
        MouseSnapshot busy;
        busy.lastError = "鼠标通信忙，请稍后刷新";
        return busy;
    }
    if (busLock.abandoned && _cachedHandle.Valid()) hid::FlushQueue(_cachedHandle.Get());
    if (forceRescan) InvalidateConnectionLocked();

    for (int attempt = 0; attempt < 2; ++attempt) {
        MouseSnapshot snap;
        const bool wasCached = _cachedHandle.Valid();
        HANDLE h = EnsureConnectedLocked();
        if (!h) {
            snap.connected = false;
            snap.lastError = "鼠标休眠或未连接";
            return snap;
        }

        snap.connected = true;
        snap.deviceName = _cachedName.empty() ? "Logitech Mouse" : _cachedName;
        snap.productId = _cachedPid;
        snap.deviceIndex = _cachedDevIdx;
        snap.isWired = (_cachedDevIdx == 0xFF);
        snap.protocolVersion = _cachedProtoVer.empty() ? "2.0+" : _cachedProtoVer;

        uint8_t replies[4][20]{};
        const bool batched = ReadLiveBatchLocked(h, replies);
        bool gotBat = ReadBatteryLocked(h, snap, batched ? replies[0] : nullptr);
        ReadDpiLocked(h, snap, batched ? replies[1] : nullptr);
        if (!gotBat && !snap.hasDpi && wasCached && attempt == 0) {
            InvalidateConnectionLocked();
            continue;
        }
        if (!gotBat && !snap.hasDpi) {
            InvalidateConnectionLocked();
            snap.connected = false;
            snap.lastError = "鼠标休眠或未连接";
            return snap;
        }
        snap.identity = _cachedIdentity;
        ReadReportRateLocked(h, snap, batched ? replies[2] : nullptr);
        ReadOnboardInfoLocked(h, snap, batched ? replies[3] : nullptr);
        return snap;
    }

    MouseSnapshot offline;
    offline.connected = false;
    offline.lastError = "鼠标休眠或未连接";
    return offline;
}

bool HidppClient::TrySetOnboardDpiIndexForValueLocked(HANDLE h, int dpi) {
    uint8_t fOb = GetFeatureLocked(h, FEAT_ONBOARD_PROFILES);
    if (fOb == 0) return false;

    // Ultra-fast 1-packet path when onboard mode + active Slot 1 DPIs are cached!
    if (_hasOnboardModeCache && _hasOnboardDescCache && _cachedObFmt == 0x04 && _hasSlot1Cache &&
        _cachedActiveSlot == 1) {
        if (!_cachedOnboardMode) return false;
        for (int i = 0; i < 5; i++) {
            if (_cachedSlot1Dpis[i] == dpi) {
                uint8_t idx = (uint8_t)i;
                uint8_t resp[20] = {};
                return CommandLocked(h, _cachedDevIdx, fOb, 12, &idx, 1, resp);
            }
        }
        return false;
    }

    uint8_t mode[20] = {};
    if (!CommandLocked(h, _cachedDevIdx, fOb, 2, nullptr, 0, mode) || mode[4] != 1) return false;

    uint8_t desc[20] = {};
    if (!CommandLocked(h, _cachedDevIdx, fOb, 0, nullptr, 0, desc) || desc[5] != 0x04) return false;

    uint8_t curProf[20] = {};
    if (!CommandLocked(h, _cachedDevIdx, fOb, 4, nullptr, 0, curProf)) return false;
    uint16_t activeSlot = (uint16_t)((curProf[4] << 8) | curProf[5]);
    if (activeSlot < 1 || activeSlot > 5) return false;

    uint8_t hdrArgs[4] = { (uint8_t)(activeSlot >> 8), (uint8_t)(activeSlot & 0xFF), 0x00, 0x00 };
    uint8_t hdr[20] = {};
    if (!CommandLocked(h, _cachedDevIdx, fOb, 5, hdrArgs, 4, hdr)) return false;

    for (int i = 0; i < 5; i++) {
        int slotDpi = hdr[7 + i * 2] | (hdr[8 + i * 2] << 8);
        if (slotDpi == dpi) {
            uint8_t idx = (uint8_t)i;
            uint8_t resp[20] = {};
            return CommandLocked(h, _cachedDevIdx, fOb, 12, &idx, 1, resp);
        }
    }
    return false;
}

bool HidppClient::SetDpi(int dpi, std::string& error) {
    error.clear();
    std::lock_guard<std::mutex> lk(_sync);
    ScopedMouseBusLock busLock(2500);
    if (!busLock.owned) {
        error = "鼠标通信忙，请稍后重试";
        return false;
    }
    dpi = std::max(100, std::min(25600, dpi));

    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool wasCached = _cachedHandle.Valid();
        HANDLE h = EnsureConnectedLocked();
        if (!h) { error = "鼠标未连接或正在休眠"; return false; }

        if (TrySetOnboardDpiIndexForValueLocked(h, dpi))
            return true;

        uint8_t fDpi = GetFeatureLocked(h, FEAT_ADJUSTABLE_DPI);
        if (fDpi == 0) {
            if (wasCached && attempt == 0) { InvalidateConnectionLocked(); continue; }
            error = "当前设备不支持可调 DPI";
            return false;
        }

        uint8_t args[3] = { 0x00, (uint8_t)((dpi >> 8) & 0xFF), (uint8_t)(dpi & 0xFF) };
        uint8_t resp[20] = {};
        if (CommandLocked(h, _cachedDevIdx, fDpi, 3, args, 3, resp)) return true;

        InvalidateConnectionLocked();
        if (!wasCached) break;
    }
    error = "写入 DPI 超时或无响应";
    return false;
}

bool HidppClient::SetReportRateHz(int hz, std::string& error) {
    error.clear();
    uint8_t intervalMs = 0;
    switch (hz) {
        case 1000: intervalMs = 1; break;
        case 500: intervalMs = 2; break;
        case 250: intervalMs = 4; break;
        case 125: intervalMs = 8; break;
        default: error = "不支持的回报率"; return false;
    }

    std::lock_guard<std::mutex> lk(_sync);
    ScopedMouseBusLock busLock(2500);
    if (!busLock.owned) {
        error = "鼠标通信忙，请稍后重试";
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool wasCached = _cachedHandle.Valid();
        HANDLE h = EnsureConnectedLocked();
        if (!h) { error = "鼠标未连接或正在休眠"; return false; }

        uint8_t fRr = GetFeatureLocked(h, FEAT_REPORT_RATE);
        if (fRr == 0) {
            if (wasCached && attempt == 0) { InvalidateConnectionLocked(); continue; }
            error = "当前设备不支持回报率设置";
            return false;
        }

        uint8_t resp[20] = {};
        if (CommandLocked(h, _cachedDevIdx, fRr, 2, &intervalMs, 1, resp)) return true;

        InvalidateConnectionLocked();
        if (!wasCached) break;
    }
    error = "写入回报率失败或超时";
    return false;
}

bool HidppClient::SetOnboardMode(bool onboard, std::string& error) {
    error.clear();
    std::lock_guard<std::mutex> lk(_sync);
    ScopedMouseBusLock busLock(2500);
    if (!busLock.owned) {
        error = "鼠标通信忙，请稍后重试";
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        const bool wasCached = _cachedHandle.Valid();
        HANDLE h = EnsureConnectedLocked();
        if (!h) { error = "鼠标未连接或正在休眠"; return false; }

        uint8_t fOb = GetFeatureLocked(h, FEAT_ONBOARD_PROFILES);
        if (fOb == 0) {
            if (wasCached && attempt == 0) { InvalidateConnectionLocked(); continue; }
            error = "当前设备不支持板载配置";
            return false;
        }

        uint8_t mode = onboard ? 1 : 2;
        uint8_t resp[20] = {};
        if (CommandLocked(h, _cachedDevIdx, fOb, 1, &mode, 1, resp)) {
            _cachedOnboardMode = onboard;
            _hasOnboardModeCache = true;
            if (!onboard) {
                _cachedActiveSlot = 0;
                _hasActiveSlotCache = true;
            } else {
                _hasActiveSlotCache = false;
            }
            return true;
        }
        InvalidateConnectionLocked();
        if (!wasCached) break;
    }
    error = "切换板载/主机模式失败";
    return false;
}

bool HidppClient::SetCurrentOnboardSlot(int slot, std::string& error) {
    error.clear();
    if (slot < 1 || slot > 5) { error = "槽位必须在 1–5 之间"; return false; }
    std::lock_guard<std::mutex> lk(_sync);
    ScopedMouseBusLock busLock(2500);
    if (!busLock.owned) {
        error = "鼠标通信忙，请稍后重试";
        return false;
    }
    HANDLE h = EnsureConnectedLocked();
    if (!h) { error = "鼠标未连接或正在休眠"; return false; }

    uint8_t fOb = GetFeatureLocked(h, FEAT_ONBOARD_PROFILES);
    if (fOb == 0) { error = "当前设备不支持板载配置"; return false; }

    uint8_t args[2] = { 0x00, (uint8_t)slot };
    uint8_t resp[20] = {};
    if (!CommandLocked(h, _cachedDevIdx, fOb, 3, args, 2, resp)) {
        error = "切换板载槽位失败";
        return false;
    }
    _cachedActiveSlot = slot;
    _hasActiveSlotCache = true;
    return true;
}

bool HidppClient::WriteOnboardSlot1(const int dpiLevels[5], int defaultDpiIndex, int reportRateHz,
                                    bool enableOnboardMode, std::string& error) {
    error.clear();
    if (!dpiLevels || defaultDpiIndex < 0 || defaultDpiIndex > 4) {
        error = "无效的板载参数";
        return false;
    }
    uint8_t rateMs = 0;
    switch (reportRateHz) {
        case 1000: rateMs = 1; break;
        case 500: rateMs = 2; break;
        case 250: rateMs = 4; break;
        case 125: rateMs = 8; break;
        default: error = "不支持的回报率"; return false;
    }

    std::lock_guard<std::mutex> lk(_sync);
    ScopedMouseBusLock busLock(5000);
    if (!busLock.owned) {
        error = "鼠标通信忙，请稍后重试";
        return false;
    }
    HANDLE h = EnsureConnectedLocked();
    if (!h) { error = "鼠标未连接或正在休眠"; return false; }

    uint8_t fOb = GetFeatureLocked(h, FEAT_ONBOARD_PROFILES);
    if (fOb == 0) { error = "当前设备不支持板载配置"; return false; }

    uint8_t desc[20] = {};
    if (!CommandLocked(h, _cachedDevIdx, fOb, 0, nullptr, 0, desc)) {
        error = "无法读取板载描述符";
        return false;
    }
    uint8_t profFmt = desc[5];
    int sectorSize = (desc[11] << 8) | desc[12];
    if (profFmt != 0x04 || (sectorSize != 255 && sectorSize != 256)) {
        error = "为保护硬件安全，仅支持 Format=0x04 且扇区=255/256 的设备";
        return false;
    }

    std::vector<uint8_t> sector;
    if (!ReadSectorLocked(h, fOb, 0x0001, sectorSize, sector)) {
        error = "读取现有板载扇区 1 失败";
        return false;
    }

    uint16_t origStored = (uint16_t)((sector[sectorSize - 2] << 8) | sector[sectorSize - 1]);
    uint16_t origCalc = Crc16Ccitt(sector.data(), (size_t)(sectorSize - 2));
    if (origStored != origCalc) {
        error = "现有板载扇区 1 CRC 不匹配，已中止写入以保护硬件";
        return false;
    }

    sector[0] = rateMs;
    sector[1] = (uint8_t)defaultDpiIndex;
    if (sector[2] > 4) sector[2] = 0;
    for (int i = 0; i < 5; i++) {
        int d = std::max(100, std::min(25600, dpiLevels[i]));
        d = ((d + 25) / 50) * 50;
        sector[3 + i * 2] = (uint8_t)(d & 0xFF);
        sector[4 + i * 2] = (uint8_t)((d >> 8) & 0xFF);
    }

    uint16_t newCrc = Crc16Ccitt(sector.data(), (size_t)(sectorSize - 2));
    sector[sectorSize - 2] = (uint8_t)((newCrc >> 8) & 0xFF);
    sector[sectorSize - 1] = (uint8_t)(newCrc & 0xFF);

    _hasSlot1Cache = false;
    uint8_t startArgs[6] = { 0x00, 0x01, 0x00, 0x00, (uint8_t)((sectorSize >> 8) & 0xFF), (uint8_t)(sectorSize & 0xFF) };
    uint8_t resp[20] = {};
    if (!CommandLocked(h, _cachedDevIdx, fOb, 6, startArgs, 6, resp, 500)) {
        error = "板载写入初始化 (fn6) 失败";
        return false;
    }

    for (int off = 0; off < sectorSize; off += 16) {
        uint8_t chunk[16] = {};
        int take = std::min(16, sectorSize - off);
        std::memcpy(chunk, sector.data() + off, (size_t)take);
        if (!CommandLocked(h, _cachedDevIdx, fOb, 7, chunk, 16, resp, 500)) {
            error = "板载数据块写入失败";
            return false;
        }
    }

    if (!CommandLocked(h, _cachedDevIdx, fOb, 8, nullptr, 0, resp, 500)) {
        error = "板载写入提交校验 (fn8) 失败";
        return false;
    }

    std::vector<uint8_t> verify;
    if (!ReadSectorLocked(h, fOb, 0x0001, sectorSize, verify) || verify != sector) {
        error = "写入后回读校验不一致";
        return false;
    }

    // Update Slot 1 cache immediately after verified flash write
    _cachedSlot1RateHz = reportRateHz;
    _cachedSlot1DefaultIdx = defaultDpiIndex;
    for (int i = 0; i < 5; i++) {
        int d = std::max(100, std::min(25600, dpiLevels[i]));
        _cachedSlot1Dpis[i] = ((d + 25) / 50) * 50;
    }
    _hasSlot1Cache = true;

    if (enableOnboardMode) {
        uint8_t mHost = 2, mOb = 1, slotArgs[2] = { 0x00, 0x01 }, defIdx = (uint8_t)defaultDpiIndex;
        CommandLocked(h, _cachedDevIdx, fOb, 1, &mHost, 1, resp);
        if (!CommandLocked(h, _cachedDevIdx, fOb, 1, &mOb, 1, resp) ||
            !CommandLocked(h, _cachedDevIdx, fOb, 3, slotArgs, 2, resp)) {
            _hasOnboardModeCache = false;
            _hasActiveSlotCache = false;
            _cachedActiveSlot = 0;
            error = "板载 S1 已写入，但激活板载槽位 1 失败";
            return false;
        }
        CommandLocked(h, _cachedDevIdx, fOb, 12, &defIdx, 1, resp);
        _cachedOnboardMode = true;
        _hasOnboardModeCache = true;
        _hasActiveSlotCache = true;
        _cachedActiveSlot = 1;
    }
    return true;
}

} // namespace checore
