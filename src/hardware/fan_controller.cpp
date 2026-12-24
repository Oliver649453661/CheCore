#include "hardware/fan_controller.hpp"
#include "core/util.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace checore {

static constexpr uint8_t kTachMsb[6] = { 0x18, 0x19, 0x1A, 0x81, 0x83, 0x4D };
static constexpr uint8_t kTachLsb[6] = { 0x0D, 0x0E, 0x0F, 0x80, 0x82, 0x4C };
static constexpr uint8_t kPwmCtrl[6] = { 0x15, 0x16, 0x17, 0x7F, 0xA7, 0xAF };
static constexpr uint8_t kSgBase[6]  = { 0x60, 0x68, 0x70, 0x78, 0xA0, 0xA8 };
static const char* kChNames[6] = { "CPU", "System 1", "System 2", "System 3", "CPU OPT", "Pump" };

// RAII guard exiting SuperIO MB PnP mode (0x02 <- 0x02)
struct ScopedPnpExit {
    AcpiWmiBridge& wmi;
    uint16_t regPort;
    uint16_t valPort;
    bool active = false;

    void Dismiss() { active = false; }
    ~ScopedPnpExit() {
        if (active) {
            std::string ignored;
            wmi.PioWrite8(regPort, 0x02, ignored);
            wmi.PioWrite8(valPort, 0x02, ignored);
        }
    }
};

// Tracked EC Bank session: reads reg 0x06 once on entry, skips redundant bank reads/writes, restores on exit
bool SuperIoFanController::EcBankSession::Enter(std::string& err) {
    if (!ctrl.ReadEc(0x06, savedBankReg, err)) return false;
    active = true;
    curBank = (uint8_t)((savedBankReg >> 5) & 0x03);
    return Select(0, err);
}

bool SuperIoFanController::EcBankSession::Select(uint8_t bank, std::string& err) {
    bank &= 0x03;
    if (curBank == bank) return true;
    uint8_t next = (uint8_t)((savedBankReg & 0x9F) | (bank << 5));
    if (!ctrl.WriteEc(0x06, next, err)) return false;
    curBank = bank;
    return true;
}

SuperIoFanController::EcBankSession::~EcBankSession() {
    if (active) {
        uint8_t origBank = (uint8_t)((savedBankReg >> 5) & 0x03);
        if (curBank != origBank) {
            std::string ignored;
            ctrl.WriteEc(0x06, savedBankReg, ignored);
        }
    }
}

// Calibrated smooth hardware curves for AMD Ryzen 7 7700 (Zen 4) + Gigabyte B650M IT8689E + RX 7900 XT.
// Flat idle plateau eliminates Zen 4 micro-spike hunting; BIOS Bank2 0x1C smoothing nibble + Delta (2-5C) smooths transitions.
SuperIoFanController::ProfilePreset SuperIoFanController::GetRecommendedPreset(const std::string& lo, int ch) {
    const bool isPump = (ch == 5);
    const bool isOpt  = (ch == 4);
    const bool isCpu  = (ch == 0 || isOpt);

    if (lo == "silent") {
        if (isPump) return { 45, 78, 55, 5 };
        if (isCpu)  return { 55, 80, isOpt ? 28 : 30, 5 };
        return { 36, 58, 28, 3 };
    }
    if (lo == "turbo") {
        if (isPump) return { 35, 68, 80, 3 };
        if (isCpu)  return { 42, 74, isOpt ? 43 : 45, 3 };
        return { 31, 48, 44, 2 };
    }
    if (lo == "full") {
        return { 20, isCpu || isPump ? 65 : 55, 100, 2 };
    }
    // "standard" (all-day quiet/cool auto recommendation replacing manual control)
    if (isPump) return { 40, 74, 65, 4 };
    if (isCpu)  return { 50, 80, isOpt ? 30 : 32, 4 };
    return { 34, 55, 32, 3 };
}

bool SuperIoFanController::ReadSio(uint16_t regPort, uint16_t valPort, uint8_t reg, uint8_t& val, std::string& err) {
    return _wmi.PioWrite8(regPort, reg, err) && _wmi.PioRead8(valPort, val, err);
}

bool SuperIoFanController::WriteSio(uint16_t regPort, uint16_t valPort, uint8_t reg, uint8_t val, std::string& err) {
    return _wmi.PioWrite8(regPort, reg, err) && _wmi.PioWrite8(valPort, val, err);
}

bool SuperIoFanController::ReadEc(uint8_t reg, uint8_t& val, std::string& err) {
    return _wmi.PioWrite8(_idxPort, reg, err) && _wmi.PioRead8(_datPort, val, err);
}

bool SuperIoFanController::WriteEc(uint8_t reg, uint8_t val, std::string& err) {
    return _wmi.PioWrite8(_idxPort, reg, err) && _wmi.PioWrite8(_datPort, val, err);
}

bool SuperIoFanController::HasAnyExtraVectorEnabled(const ChannelRegisterState& st) {
    return (st.bank2EvZa & 0x80) != 0
        || (st.bank2EvZb & 0x80) != 0
        || (st.bank2EvZc & 0x80) != 0
        || (st.bank3EvZdi & 0x3F) != 0;
}

static bool TryParseBootIdUtc100ns(const std::string& s, int64_t& outUtcTicks) {
    if (s.size() < 14) return false;
    for (size_t i = 0; i < 14; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    auto num = [&](size_t off, size_t len) -> WORD {
        unsigned v = 0;
        for (size_t i = 0; i < len; ++i) v = v * 10u + unsigned(s[off + i] - '0');
        return static_cast<WORD>(v);
    };
    SYSTEMTIME st{};
    st.wYear = num(0, 4);
    st.wMonth = num(4, 2);
    st.wDay = num(6, 2);
    st.wHour = num(8, 2);
    st.wMinute = num(10, 2);
    st.wSecond = num(12, 2);
    FILETIME ft{};
    if (!SystemTimeToFileTime(&st, &ft)) return false;
    int64_t ticks = static_cast<int64_t>((static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
    if (s.size() >= 21 && s[14] == '.') {
        int64_t usec = 0;
        bool okUsec = true;
        for (size_t i = 15; i < 21; ++i) {
            if (s[i] < '0' || s[i] > '9') { okUsec = false; break; }
            usec = usec * 10 + (s[i] - '0');
        }
        if (okUsec) ticks += usec * 10;
    }
    if (s.size() >= 25 && (s[21] == '+' || s[21] == '-') &&
        s[22] >= '0' && s[22] <= '9' && s[23] >= '0' && s[23] <= '9' && s[24] >= '0' && s[24] <= '9') {
        int64_t tzMin = (s[22] - '0') * 100 + (s[23] - '0') * 10 + (s[24] - '0');
        if (s[21] == '+')
            ticks -= tzMin * 60LL * 10000000LL;
        else
            ticks += tzMin * 60LL * 10000000LL;
    } else {
        return false;
    }
    outUtcTicks = ticks;
    return true;
}

bool SuperIoFanController::BootIdsMatch(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return false;
    if (a == b) return true;
    int64_t utcA = 0, utcB = 0;
    if (TryParseBootIdUtc100ns(a, utcA) && TryParseBootIdUtc100ns(b, utcB)) {
        const int64_t diff = utcA >= utcB ? (utcA - utcB) : (utcB - utcA);
        return diff <= 5LL * 10000000LL; // <= 5s NTP clock adjustment tolerance in UTC
    }
    return a.size() >= 14 && b.size() >= 14 && a.compare(0, 14, b, 0, 14) == 0;
}

bool SuperIoFanController::IsBaselineFromDifferentBoot(const std::string& currentBootId) {
    std::string raw;
    if (!ReadFileUtf8(GetBaselinePath(), raw)) return false;
    JsonValue j;
    if (!ParseJson(raw, j) || j.type != JsonValue::Type::Object) return false;
    auto* v = j.Find("BootSessionId");
    return v && v->type == JsonValue::Type::String && !BootIdsMatch(v->str, currentBootId);
}

static bool ParseChannelsJson(const JsonValue& j, std::array<ChannelRegisterState, 6>& out) {
    auto* chs = j.Find("Channels");
    if (!chs || chs->type != JsonValue::Type::Array || chs->arr.size() != 6) return false;
    for (int i = 0; i < 6; i++) {
        const auto& o = chs->arr[i];
        if (o.type != JsonValue::Type::Object) return false;
        auto getB = [&](const char* k) -> uint8_t {
            auto* f = o.Find(k);
            return f ? (uint8_t)(f->AsInt() & 0xFF) : 0;
        };
        out[i].pwmCtrl = getB("PwmCtrl");
        out[i].offTemp = getB("OffTemp");
        out[i].startTemp = getB("StartTemp");
        out[i].fullTemp = getB("FullTemp");
        out[i].startPwm = getB("StartPwm");
        out[i].slopeCtl = getB("SlopeCtl");
        out[i].delta = getB("Delta");
        out[i].target = getB("Target");
        out[i].bank2SlopeDec = getB("Bank2SlopeDec");
        out[i].bank2EvZa = getB("Bank2EvZa");
        out[i].bank2EvZb = getB("Bank2EvZb");
        out[i].bank2EvZc = getB("Bank2EvZc");
        out[i].bank3EvZdi = getB("Bank3EvZdi");
    }
    return true;
}

bool SuperIoFanController::TryLoadBootBaselineFast(const std::string& bootId, std::string& outFwVer,
                                                   uint16_t& outChipId, uint16_t& outIdxPort, uint16_t& outDatPort,
                                                   std::array<ChannelRegisterState, 6>& out) {
    if (bootId.empty()) return false;
    std::string raw;
    if (!ReadFileUtf8(GetBaselinePath(), raw)) return false;
    JsonValue j;
    if (!ParseJson(raw, j) || j.type != JsonValue::Type::Object) return false;
    auto* bId = j.Find("BootSessionId");
    if (!bId || !BootIdsMatch(bId->AsString(), bootId)) return false;
    auto* cid = j.Find("ChipId");
    auto* idx = j.Find("IdxPort");
    auto* dat = j.Find("DatPort");
    if (!cid || !idx || !dat) return false;
    int chip = cid->AsInt(), iPort = idx->AsInt(), dPort = dat->AsInt();
    const bool validChip = (chip == 0x8689 || chip == 0x8688 || chip == 0x8686 || chip == 0x8696 || chip == 0x8698);
    if (!validChip || iPort < 0x0100 || iPort >= 0xFFF0 || dPort != iPort + 1) return false;
    if (!ParseChannelsJson(j, out)) return false;
    outFwVer = j.Find("BiosFwVer") ? j.Find("BiosFwVer")->AsString() : std::string{};
    outChipId = (uint16_t)chip;
    outIdxPort = (uint16_t)iPort;
    outDatPort = (uint16_t)dPort;
    return true;
}

bool SuperIoFanController::TryLoadMatchingBootBaseline(const std::string& bootId, const std::string& fwVer,
                                                       uint16_t chipId, uint16_t idxPort, uint16_t datPort,
                                                       std::array<ChannelRegisterState, 6>& out) {
    if (bootId.empty()) return false;
    std::string raw;
    if (!ReadFileUtf8(GetBaselinePath(), raw)) return false;
    JsonValue j;
    if (!ParseJson(raw, j) || j.type != JsonValue::Type::Object) return false;
    if (!j.Find("BootSessionId") || !BootIdsMatch(j.Find("BootSessionId")->AsString(), bootId)) return false;
    if (j.Find("BiosFwVer") && j.Find("BiosFwVer")->AsString() != fwVer) return false;
    if (!j.Find("ChipId") || j.Find("ChipId")->AsInt() != (int)chipId) return false;
    if (!j.Find("IdxPort") || j.Find("IdxPort")->AsInt() != (int)idxPort) return false;
    if (!j.Find("DatPort") || j.Find("DatPort")->AsInt() != (int)datPort) return false;
    return ParseChannelsJson(j, out);
}

bool SuperIoFanController::TrySaveBootBaseline(const std::string& bootId, const std::string& fwVer,
                                               uint16_t chipId, uint16_t idxPort, uint16_t datPort,
                                               const std::array<ChannelRegisterState, 6>& channels) {
    JsonValue root = JsonValue::MakeObject();
    root.Set("BootSessionId", JsonValue::MakeString(bootId));
    root.Set("BiosFwVer", JsonValue::MakeString(fwVer));
    root.Set("ChipId", JsonValue::MakeInt(chipId));
    root.Set("IdxPort", JsonValue::MakeInt(idxPort));
    root.Set("DatPort", JsonValue::MakeInt(datPort));
    JsonValue arr = JsonValue::MakeArray();
    for (int i = 0; i < 6; i++) {
        JsonValue c = JsonValue::MakeObject();
        c.Set("PwmCtrl", JsonValue::MakeInt(channels[i].pwmCtrl));
        c.Set("OffTemp", JsonValue::MakeInt(channels[i].offTemp));
        c.Set("StartTemp", JsonValue::MakeInt(channels[i].startTemp));
        c.Set("FullTemp", JsonValue::MakeInt(channels[i].fullTemp));
        c.Set("StartPwm", JsonValue::MakeInt(channels[i].startPwm));
        c.Set("SlopeCtl", JsonValue::MakeInt(channels[i].slopeCtl));
        c.Set("Delta", JsonValue::MakeInt(channels[i].delta));
        c.Set("Target", JsonValue::MakeInt(channels[i].target));
        c.Set("Bank2SlopeDec", JsonValue::MakeInt(channels[i].bank2SlopeDec));
        c.Set("Bank2EvZa", JsonValue::MakeInt(channels[i].bank2EvZa));
        c.Set("Bank2EvZb", JsonValue::MakeInt(channels[i].bank2EvZb));
        c.Set("Bank2EvZc", JsonValue::MakeInt(channels[i].bank2EvZc));
        c.Set("Bank3EvZdi", JsonValue::MakeInt(channels[i].bank3EvZdi));
        arr.Push(std::move(c));
    }
    root.Set("Channels", std::move(arr));
    std::string ignored;
    return WriteFileAtomicUtf8(GetBaselinePath(), DumpJson(root, false), ignored);
}

bool SuperIoFanController::CaptureAllChannelsLocked(EcBankSession& bank, std::array<ChannelRegisterState, 6>& out, std::string& err) {
    if (!bank.Select(0, err)) return false;
    for (int i = 0; i < 6; i++) {
        uint8_t sg = kSgBase[i];
        if (!ReadEc(kPwmCtrl[i], out[i].pwmCtrl, err) ||
            !ReadEc((uint8_t)(sg + 0), out[i].offTemp, err) ||
            !ReadEc((uint8_t)(sg + 1), out[i].startTemp, err) ||
            !ReadEc((uint8_t)(sg + 2), out[i].fullTemp, err) ||
            !ReadEc((uint8_t)(sg + 3), out[i].startPwm, err) ||
            !ReadEc((uint8_t)(sg + 4), out[i].slopeCtl, err) ||
            !ReadEc((uint8_t)(sg + 5), out[i].delta, err) ||
            !ReadEc((uint8_t)(sg + 6), out[i].target, err))
            return false;
    }

    if (!bank.Select(2, err)) return false;
    for (int i = 0; i < 6; i++) {
        uint8_t ev = (uint8_t)(0x10 + i * 0x10);
        if (!ReadEc((uint8_t)(ev + 0x0C), out[i].bank2SlopeDec, err) ||
            !ReadEc((uint8_t)(ev + 0x02), out[i].bank2EvZa, err) ||
            !ReadEc((uint8_t)(ev + 0x06), out[i].bank2EvZb, err) ||
            !ReadEc((uint8_t)(ev + 0x0A), out[i].bank2EvZc, err))
            return false;
    }

    if (!bank.Select(3, err)) return false;
    for (int i = 0; i < 6; i++) {
        uint8_t ev = (uint8_t)(0x10 + i * 0x10);
        if (!ReadEc((uint8_t)(ev + 0x0C), out[i].bank3EvZdi, err))
            return false;
    }
    return true;
}

bool SuperIoFanController::EnsureInitializedLocked(std::string& err) {
    err.clear();
    if (_initialized) return true;
    if (!_wmi.Connect()) {
        err = _wmi.LastError();
        if (err.empty()) err = "BIOS ACPI 接口不可用";
        return false;
    }

    std::string bootId;
    _wmi.ReadLastBootUpTime(bootId);

    BusLockGuard isa;
    if (!_wmi.AcquireIsaLock(isa, 2000, err)) return false;

    // Fast-attach path: when boot baseline matches this boot session, verify ITE vendor ID (0x90) in 1 read,
    // completely skipping GsaGetFWVerString and 0x2E/0x4E SuperIO PnP probing!
    std::string cachedFw;
    uint16_t cachedChip = 0, cachedIdx = 0, cachedDat = 0;
    std::array<ChannelRegisterState, 6> trusted{};
    if (TryLoadBootBaselineFast(bootId, cachedFw, cachedChip, cachedIdx, cachedDat, trusted)) {
        _idxPort = cachedIdx;
        _datPort = cachedDat;
        uint8_t vendor = 0;
        std::string stepErr;
        EcBankSession bank{ *this };
        if (bank.Enter(stepErr) && ReadEc(0x58, vendor, stepErr) && vendor == 0x90) {
            _chipId = cachedChip;
            _biosFwVer = cachedFw;
            _bootSessionId = bootId;
            _biosBaseline = trusted;
            _hasTrustedBiosBaseline = true;
            _initialized = true;
            return true;
        }
        _idxPort = _datPort = 0;
    }

    // Cold discovery path (first launch after reboot)
    std::string fwVer, ignored;
    _wmi.GetFwVerString(fwVer, ignored);

    uint16_t foundChip = 0, foundIdx = 0, foundDat = 0;
    const uint16_t ports[2] = { 0x2E, 0x4E };
    for (uint16_t regPort : ports) {
        uint16_t valPort = (uint16_t)(regPort + 1);
        ScopedPnpExit pnp{ _wmi, regPort, valPort };
        std::string stepErr;
        if (!_wmi.PioWrite8(regPort, 0x87, stepErr) ||
            !_wmi.PioWrite8(regPort, 0x01, stepErr) ||
            !_wmi.PioWrite8(regPort, 0x55, stepErr) ||
            !_wmi.PioWrite8(regPort, regPort == 0x2E ? 0x55 : 0xAA, stepErr))
            continue;
        pnp.active = true;

        uint8_t hi = 0, lo = 0;
        if (!ReadSio(regPort, valPort, 0x20, hi, stepErr) || !ReadSio(regPort, valPort, 0x21, lo, stepErr))
            continue;
        uint16_t cid = (uint16_t)((hi << 8) | lo);
        if (cid == 0x8689 || cid == 0x8688 || cid == 0x8686 || cid == 0x8696 || cid == 0x8698) {
            uint8_t bHi = 0, bLo = 0;
            if (!WriteSio(regPort, valPort, 0x07, 0x04, stepErr) ||
                !ReadSio(regPort, valPort, 0x60, bHi, stepErr) ||
                !ReadSio(regPort, valPort, 0x61, bLo, stepErr))
                continue;
            uint16_t ecBase = (uint16_t)((bHi << 8) | bLo);
            WriteSio(regPort, valPort, 0x02, 0x02, stepErr);
            pnp.Dismiss();

            if (ecBase >= 0x0100 && ecBase < 0xFFF0) {
                _idxPort = (uint16_t)(ecBase + 5);
                _datPort = (uint16_t)(ecBase + 6);
                uint8_t vendor = 0;
                EcBankSession bank{ *this };
                if (bank.Enter(stepErr) && ReadEc(0x58, vendor, stepErr) && vendor == 0x90) {
                    foundChip = cid;
                    foundIdx = _idxPort;
                    foundDat = _datPort;
                    break;
                }
            }
        }
    }

    if (foundChip == 0) {
        _idxPort = _datPort = 0;
        err = "未检测到支持的 ITE SuperIO 风扇芯片 (IT8689E/IT8688E)";
        return false;
    }

    bool trustedOk = TryLoadMatchingBootBaseline(bootId, fwVer, foundChip, foundIdx, foundDat, trusted);
    if (!trustedOk) {
        std::array<ChannelRegisterState, 6> live{};
        EcBankSession bank{ *this };
        if (!bank.Enter(err) || !CaptureAllChannelsLocked(bank, live, err)) {
            _idxPort = _datPort = 0;
            return false;
        }
        _cachedChannels = live;
        _channelCacheValid = true;
        _lastChannelSyncTick = GetTickCount64();
        const bool criticalAuto = (live[0].pwmCtrl & 0x80) != 0 && (live[4].pwmCtrl & 0x80) != 0 &&
                                  (live[5].pwmCtrl & 0x80) != 0;
        if (!bootId.empty() && criticalAuto &&
            (!FileExistsW(GetBaselinePath()) || IsBaselineFromDifferentBoot(bootId))) {
            if (TrySaveBootBaseline(bootId, fwVer, foundChip, foundIdx, foundDat, live)) {
                trusted = live;
                trustedOk = true;
            }
        }
        if (!trustedOk) trusted = live;
    }

    _chipId = foundChip;
    _idxPort = foundIdx;
    _datPort = foundDat;
    _biosFwVer = fwVer;
    _bootSessionId = bootId;
    _biosBaseline = trusted;
    _hasTrustedBiosBaseline = trustedOk;
    _initialized = true;
    return true;
}

FanSystemSnapshot SuperIoFanController::ReadSnapshot(bool forceRescan) {
    FanSystemSnapshot snap;
    std::lock_guard<std::mutex> lk(_lock);
    std::string err;
    if (!EnsureInitializedLocked(err)) {
        snap.connected = false;
        snap.error = err;
        return snap;
    }

    BusLockGuard isa;
    if (!_wmi.AcquireIsaLock(isa, 1500, err)) {
        snap.connected = false;
        snap.error = err;
        return snap;
    }

    EcBankSession bank{ *this };
    if (!bank.Enter(err)) {
        snap.connected = false;
        snap.error = err;
        return snap;
    }

    // Re-read full 168-RPC channel config registers only on first poll, forceRescan, or 30s drift-check!
    // Routine 3s telemetry polls only read active temps + present tachs (~24 WMI RPCs vs 208 WMI RPCs = 8.7x fewer!).
    const ULONGLONG now = GetTickCount64();
    const bool needFullSync = forceRescan || !_channelCacheValid || (now - _lastChannelSyncTick >= 30000ULL);
    if (needFullSync) {
        if (!CaptureAllChannelsLocked(bank, _cachedChannels, err)) {
            snap.connected = false;
            snap.error = err;
            return snap;
        }
        _channelCacheValid = true;
        _lastChannelSyncTick = now;
    }

    if (!bank.Select(0, err)) {
        snap.connected = false;
        snap.error = err;
        return snap;
    }

    // Read core 4 thermal sensors (0=Sys, 1=VRM, 2=CPU, 3=PCH) and extra 4/5 only if any channel references them
    int maxTempIdx = 3;
    for (int i = 0; i < 6; i++) {
        int src = (_cachedChannels[i].pwmCtrl >> 3) & 0x07;
        if (src > maxTempIdx && src < 6) maxTempIdx = src;
    }
    for (int t = 0; t <= maxTempIdx; t++) {
        uint8_t tv = 0;
        if (!ReadEc((uint8_t)(0x29 + t), tv, err)) { snap.connected = false; snap.error = err; return snap; }
        snap.allTempsC[t] = (int8_t)tv;
    }
    snap.systemTempC = snap.allTempsC[0];
    snap.vrmTempC = snap.allTempsC[1];
    snap.cpuTempC = snap.allTempsC[2];
    snap.pchTempC = snap.allTempsC[3];

    for (int i = 0; i < 6; i++) {
        int rpm = 0;
        // On routine polls skip unplugged headers (always probe all 6 on full sync to detect hot-plugged fans)
        if (needFullSync || _everSeenSpinning[i] || i == 0 || i == 4) {
            uint8_t lsb = 0, msb = 0;
            if (!ReadEc(kTachLsb[i], lsb, err) || !ReadEc(kTachMsb[i], msb, err)) {
                snap.connected = false;
                snap.error = err;
                return snap;
            }
            int raw = (msb << 8) | lsb;
            rpm = (raw > 0x3F && raw < 0xFFFF) ? (int)std::lround(1350000.0 / (2.0 * raw)) : 0;
            if (rpm > 0) _everSeenSpinning[i] = true;
        }

        const auto& st = _cachedChannels[i];
        bool isAuto = (st.pwmCtrl & 0x80) != 0;
        int tempSrc = (st.pwmCtrl >> 3) & 0x07;
        int srcTemp = (tempSrc >= 0 && tempSrc < 6) ? snap.allTempsC[tempSrc] : snap.cpuTempC;
        int startTemp = (int8_t)st.startTemp;
        int fullTemp = (int8_t)st.fullTemp;

        int effPwm = 0;
        if (!isAuto) {
            effPwm = st.startPwm;
        } else {
            // On IT8689E sg+4 is an 8-bit slope register (NOT bit7 FANSMT); match true hardware slope
            double slope = (double)st.slopeCtl + (((st.bank2SlopeDec & 0x70) >> 4) / 8.0);
            if (srcTemp >= fullTemp) effPwm = 255;
            else if (srcTemp <= startTemp) effPwm = st.startPwm;
            else effPwm = std::min(255, std::max((int)st.startPwm, (int)std::lround(st.startPwm + (srcTemp - startTemp) * slope)));
        }

        FanChannelSnapshot ch;
        ch.index = i;
        ch.name = kChNames[i];
        ch.rpm = rpm;
        ch.isAuto = isAuto;
        ch.hasExtraVectors = HasAnyExtraVectorEnabled(st);
        ch.manualAllowed = !IsCriticalAutonomousOnlyChannel(i);
        ch.tempSourceIndex = tempSrc;
        ch.sourceTempC = srcTemp;
        ch.effectivePercent = (int)std::lround(effPwm * 100.0 / 255.0);
        ch.startTempC = startTemp;
        ch.fullTempC = fullTemp;
        ch.startPercent = (int)std::lround(st.startPwm * 100.0 / 255.0);
        ch.isPresent = (rpm > 0) || _everSeenSpinning[i] || (i == 0);
        snap.channels.push_back(std::move(ch));
    }

    char buf[32];
    std::snprintf(buf, sizeof(buf), "ITE IT%04XE", _chipId);
    snap.chipName = buf;
    std::snprintf(buf, sizeof(buf), "0x%04X/0x%04X", _idxPort, _datPort);
    snap.ecPorts = buf;
    snap.connected = true;
    snap.hasTrustedBiosBaseline = _hasTrustedBiosBaseline;
    return snap;
}

bool SuperIoFanController::DisableExtraVectorsLocked(EcBankSession& bank, int idx, std::string& err) {
    if (_channelCacheValid && !HasAnyExtraVectorEnabled(_cachedChannels[idx])) return true;

    uint8_t ev = (uint8_t)(0x10 + idx * 0x10);
    if (!bank.Select(2, err)) return false;
    uint8_t v = 0;
    if (!ReadEc((uint8_t)(ev + 0x02), v, err)) return false;
    if (v & 0x80) { v &= 0x7F; if (!WriteEc((uint8_t)(ev + 0x02), v, err)) return false; }
    _cachedChannels[idx].bank2EvZa = v;

    if (!ReadEc((uint8_t)(ev + 0x06), v, err)) return false;
    if (v & 0x80) { v &= 0x7F; if (!WriteEc((uint8_t)(ev + 0x06), v, err)) return false; }
    _cachedChannels[idx].bank2EvZb = v;

    if (!ReadEc((uint8_t)(ev + 0x0A), v, err)) return false;
    if (v & 0x80) { v &= 0x7F; if (!WriteEc((uint8_t)(ev + 0x0A), v, err)) return false; }
    _cachedChannels[idx].bank2EvZc = v;

    if (!bank.Select(3, err)) return false;
    if (!ReadEc((uint8_t)(ev + 0x0C), v, err)) return false;
    if (v & 0x3F) { v &= 0xC0; if (!WriteEc((uint8_t)(ev + 0x0C), v, err)) return false; }
    _cachedChannels[idx].bank3EvZdi = v;
    return true;
}

bool SuperIoFanController::RestoreSingleChannelLocked(EcBankSession& bank, int i, const ChannelRegisterState& b, std::string& err) {
    uint8_t ev = (uint8_t)(0x10 + i * 0x10);
    if (!bank.Select(2, err) ||
        !WriteEc((uint8_t)(ev + 0x0C), b.bank2SlopeDec, err) ||
        !WriteEc((uint8_t)(ev + 0x02), b.bank2EvZa, err) ||
        !WriteEc((uint8_t)(ev + 0x06), b.bank2EvZb, err) ||
        !WriteEc((uint8_t)(ev + 0x0A), b.bank2EvZc, err))
        return false;

    if (!bank.Select(3, err) || !WriteEc((uint8_t)(ev + 0x0C), b.bank3EvZdi, err))
        return false;

    uint8_t sg = kSgBase[i];
    if (!bank.Select(0, err) ||
        !WriteEc((uint8_t)(sg + 0), b.offTemp, err) ||
        !WriteEc((uint8_t)(sg + 1), b.startTemp, err) ||
        !WriteEc((uint8_t)(sg + 2), b.fullTemp, err) ||
        !WriteEc((uint8_t)(sg + 3), b.startPwm, err) ||
        !WriteEc((uint8_t)(sg + 4), b.slopeCtl, err) ||
        !WriteEc((uint8_t)(sg + 5), b.delta, err) ||
        !WriteEc((uint8_t)(sg + 6), b.target, err) ||
        !WriteEc(kPwmCtrl[i], b.pwmCtrl, err))
        return false;

    _cachedChannels[i] = b;
    return true;
}

bool SuperIoFanController::WriteManualPercentLocked(EcBankSession& bank, int index, int percent, std::string& err) {
    int clamped = std::max(25, std::min(100, percent));
    uint8_t pwm = (uint8_t)std::lround(clamped * 255.0 / 100.0);

    if (!DisableExtraVectorsLocked(bank, index, err)) return false;

    if (!bank.Select(0, err)) return false;
    uint8_t pwmReg = (uint8_t)(kSgBase[index] + 3);
    if (!WriteEc(pwmReg, pwm, err)) return false;

    uint8_t curCtrl = _channelCacheValid ? _cachedChannels[index].pwmCtrl : 0;
    if (!_channelCacheValid && !ReadEc(kPwmCtrl[index], curCtrl, err)) return false;
    uint8_t nextCtrl = (uint8_t)(curCtrl & 0x7F);
    if (!WriteEc(kPwmCtrl[index], nextCtrl, err)) return false;

    uint8_t rbPwm = 0, rbCtrl = 0;
    if (!ReadEc(pwmReg, rbPwm, err) || !ReadEc(kPwmCtrl[index], rbCtrl, err) || rbPwm != pwm || (rbCtrl & 0x80) != 0) {
        _channelCacheValid = false;
        err = std::string(kChNames[index]) + " 定速寄存器回读校验失败";
        return false;
    }
    _cachedChannels[index].startPwm = rbPwm;
    _cachedChannels[index].pwmCtrl = rbCtrl;
    return true;
}

bool SuperIoFanController::WriteSmartGuardianCurveLocked(EcBankSession& bank, int index, int startTempC, int fullTempC,
                                                         int startPercent, int tempSource, int deltaC, std::string& err) {
    bool isCpu = IsCriticalAutonomousOnlyChannel(index);
    int sPct = std::max(25, std::min(100, startPercent));
    int sTemp = std::max(15, std::min(60, startTempC));
    int maxFull = isCpu ? 80 : 85;
    int fTemp = std::max(sTemp + 10, std::min(maxFull, fullTempC));
    uint8_t startPwm = (uint8_t)std::lround(sPct * 255.0 / 100.0);

    double slope = (255.0 - startPwm) / (double)(fTemp - sTemp);
    slope = std::max(0.125, std::min(127.0, slope));
    int intPart = (int)std::floor(slope);
    int frac3 = (int)std::lround((slope - intPart) * 8.0);
    if (frac3 >= 8) { intPart = std::min(127, intPart + 1); frac3 = 0; }

    if (!DisableExtraVectorsLocked(bank, index, err)) return false;

    // Bank 2 reg 0x1C+i*0x10: bits[6:4] = fractional slope (/8); preserve bits[7] & [3:0] (BIOS 0x0D smoothing clock!)
    if (!bank.Select(2, err)) return false;
    uint8_t decReg = (uint8_t)(0x1C + index * 0x10);
    uint8_t oldDec = _channelCacheValid ? _cachedChannels[index].bank2SlopeDec : 0;
    if (!_channelCacheValid && !ReadEc(decReg, oldDec, err)) return false;
    uint8_t nextDec = (uint8_t)((oldDec & 0x8F) | ((frac3 & 0x07) << 4));
    if (nextDec != oldDec && !WriteEc(decReg, nextDec, err)) return false;

    if (!bank.Select(0, err)) return false;
    uint8_t sg = kSgBase[index];
    uint8_t oldSlopeCtl = _channelCacheValid ? _cachedChannels[index].slopeCtl : 0;
    uint8_t oldDelta    = _channelCacheValid ? _cachedChannels[index].delta : 0;
    uint8_t curCtrl     = _channelCacheValid ? _cachedChannels[index].pwmCtrl : 0;
    if (!_channelCacheValid) {
        if (!ReadEc((uint8_t)(sg + 4), oldSlopeCtl, err) ||
            !ReadEc((uint8_t)(sg + 5), oldDelta, err) ||
            !ReadEc(kPwmCtrl[index], curCtrl, err))
            return false;
    }

    // CRITICAL IT8689E INVARIANT: sg+4 is an 8-bit integer slope — bit7 MUST stay 0 (setting 0x80 adds +128 slope and pegs fans at 100%!).
    // Hardware PWM smoothing is controlled by BIOS Bank2 reg 0x1C low nibble (0x0D), preserved above; sg+5 bits[4:0] = Delta hysteresis (1..5C).
    uint8_t nextSlopeCtl = (uint8_t)(intPart & 0x7F);
    uint8_t clampedDelta = (uint8_t)std::max(1, std::min(5, deltaC));
    uint8_t nextDelta    = (uint8_t)((oldDelta & 0xE0) | (clampedDelta & 0x1F));
    uint8_t nextCtrl     = (uint8_t)((curCtrl & 0x47) | 0x80 | ((tempSource & 0x07) << 3));

    auto writeIfDirty = [&](uint8_t reg, uint8_t curVal, uint8_t nextVal) -> bool {
        if (_channelCacheValid && curVal == nextVal) return true;
        return WriteEc(reg, nextVal, err);
    };

    const auto& c = _cachedChannels[index];
    if (!writeIfDirty((uint8_t)(sg + 0), c.offTemp, 0) ||
        !writeIfDirty((uint8_t)(sg + 1), c.startTemp, (uint8_t)sTemp) ||
        !writeIfDirty((uint8_t)(sg + 2), c.fullTemp, (uint8_t)fTemp) ||
        !writeIfDirty((uint8_t)(sg + 3), c.startPwm, startPwm) ||
        !writeIfDirty((uint8_t)(sg + 4), oldSlopeCtl, nextSlopeCtl) ||
        !writeIfDirty((uint8_t)(sg + 5), oldDelta, nextDelta) ||
        !writeIfDirty((uint8_t)(sg + 6), c.target, 0) ||
        !writeIfDirty(kPwmCtrl[index], curCtrl, nextCtrl))
        return false;

    uint8_t rbCtrl = 0, rbFull = 0, rbStart = 0, rbSlope = 0;
    if (!ReadEc(kPwmCtrl[index], rbCtrl, err) || !ReadEc((uint8_t)(sg + 2), rbFull, err) ||
        !ReadEc((uint8_t)(sg + 3), rbStart, err) || !ReadEc((uint8_t)(sg + 4), rbSlope, err) ||
        (rbCtrl & 0x80) == 0 || rbFull != (uint8_t)fTemp || rbStart != startPwm || rbSlope != nextSlopeCtl) {
        _channelCacheValid = false;
        err = std::string(kChNames[index]) + " 硬件曲线寄存器回读校验失败";
        return false;
    }

    auto& dst = _cachedChannels[index];
    dst.bank2SlopeDec = nextDec;
    dst.offTemp = 0;
    dst.startTemp = (uint8_t)sTemp;
    dst.fullTemp = (uint8_t)fTemp;
    dst.startPwm = startPwm;
    dst.slopeCtl = rbSlope;
    dst.delta = nextDelta;
    dst.target = 0;
    dst.pwmCtrl = rbCtrl;
    return true;
}

std::string SuperIoFanController::RollbackChannelsLocked(EcBankSession& bank, const std::array<ChannelRegisterState, 6>& snap, const std::vector<int>& indices) {
    std::string failed;
    for (int idx : indices) {
        std::string e;
        if (!RestoreSingleChannelLocked(bank, idx, snap[idx], e)) {
            if (!failed.empty()) failed += ", ";
            failed += std::string(kChNames[idx]) + ":" + e;
        }
    }
    return failed;
}

bool SuperIoFanController::ApplyProfile(const std::string& profileName, const FanChannelConfig customChannels[6], std::string& err) {
    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureInitializedLocked(err)) return false;

    BusLockGuard isa;
    if (!_wmi.AcquireIsaLock(isa, 2000, err)) return false;

    EcBankSession bank{ *this };
    if (!bank.Enter(err)) return false;

    std::string lo = ToLowerAscii(TrimAscii(profileName));
    if (lo == "bios") {
        if (!_hasTrustedBiosBaseline) {
            err = "当前启动周期无可用 BIOS 基线（重启电脑后首次运行将自动捕获）";
            return false;
        }
        for (int i = 0; i < 6; i++) {
            if (!RestoreSingleChannelLocked(bank, i, _biosBaseline[i], err)) {
                _channelCacheValid = false;
                return false;
            }
        }
        _channelCacheValid = true;
        _lastChannelSyncTick = GetTickCount64();
        return true;
    }

    // Always capture live EC state before modifying registers so cross-process or BIOS changes are never skipped.
    if (!CaptureAllChannelsLocked(bank, _cachedChannels, err)) {
        _channelCacheValid = false;
        return false;
    }
    _channelCacheValid = true;
    _lastChannelSyncTick = GetTickCount64();
    if (lo != "custom") {
        std::string ignored;
        if (bank.Select(0, ignored)) {
            for (int i = 0; i < 6; i++) {
                if (_everSeenSpinning[i]) continue;
                uint8_t lsb = 0, msb = 0;
                if (ReadEc(kTachLsb[i], lsb, ignored) && ReadEc(kTachMsb[i], msb, ignored)) {
                    int raw = (msb << 8) | lsb;
                    if (raw > 0x3F && raw < 0xFFFF) _everSeenSpinning[i] = true;
                }
            }
        }
    }

    const std::array<ChannelRegisterState, 6> preWrite = _cachedChannels;
    std::vector<int> modified;
    for (int i = 0; i < 6; i++) {
        bool isCpu = IsCriticalAutonomousOnlyChannel(i);
        bool ok = true;
        if (lo == "custom") {
            if (!customChannels || !customChannels[i].overrideEnabled) continue;
            modified.push_back(i);
            const auto& ch = customChannels[i];
            ok = (ch.customManual && !isCpu)
                ? WriteManualPercentLocked(bank, i, ch.manualPercent, err)
                : WriteSmartGuardianCurveLocked(bank, i, ch.startTempC, ch.fullTempC, ch.startPercent,
                                                isCpu ? 2 : 0, isCpu ? 4 : 3, err);
        } else {
            if (!_everSeenSpinning[i] && i != 0 && i != 4) continue;
            modified.push_back(i);
            const ProfilePreset p = GetRecommendedPreset(lo, i);
            ok = WriteSmartGuardianCurveLocked(bank, i, p.startTempC, p.fullTempC, p.startPercent,
                                               isCpu ? 2 : 0, p.deltaC, err);
        }
        if (!ok) {
            std::string rb = RollbackChannelsLocked(bank, preWrite, modified);
            _channelCacheValid = false;
            err = rb.empty() ? ("写入风扇预设失败（已回滚）: " + err) : ("写入失败且回滚不完整: " + err + " / " + rb);
            return false;
        }
    }
    _lastChannelSyncTick = GetTickCount64();
    err.clear();
    return true;
}

bool SuperIoFanController::SetSingleChannelManual(int channelIndex, int percent, std::string& err) {
    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureInitializedLocked(err)) return false;
    if (channelIndex < 0 || channelIndex >= 6) { err = "无效的风扇通道索引"; return false; }
    if (IsCriticalAutonomousOnlyChannel(channelIndex)) {
        err = std::string(kChNames[channelIndex]) + " 为核心散热通道，仅允许硬件智能温控曲线（防过热）";
        return false;
    }
    BusLockGuard isa;
    if (!_wmi.AcquireIsaLock(isa, 2000, err)) return false;
    EcBankSession bank{ *this };
    if (!bank.Enter(err)) return false;
    if (!CaptureAllChannelsLocked(bank, _cachedChannels, err)) {
        _channelCacheValid = false;
        return false;
    }
    _channelCacheValid = true;
    const std::array<ChannelRegisterState, 6> pre = _cachedChannels;
    if (!WriteManualPercentLocked(bank, channelIndex, percent, err)) {
        RollbackChannelsLocked(bank, pre, { channelIndex });
        _channelCacheValid = false;
        return false;
    }
    _lastChannelSyncTick = GetTickCount64();
    return true;
}

bool SuperIoFanController::SetSingleChannelCurve(int channelIndex, int startTempC, int fullTempC, int startPercent, std::string& err) {
    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureInitializedLocked(err)) return false;
    if (channelIndex < 0 || channelIndex >= 6) { err = "无效的风扇通道索引"; return false; }
    BusLockGuard isa;
    if (!_wmi.AcquireIsaLock(isa, 2000, err)) return false;
    EcBankSession bank{ *this };
    if (!bank.Enter(err)) return false;
    if (!CaptureAllChannelsLocked(bank, _cachedChannels, err)) {
        _channelCacheValid = false;
        return false;
    }
    _channelCacheValid = true;
    const std::array<ChannelRegisterState, 6> pre = _cachedChannels;
    bool isCpu = IsCriticalAutonomousOnlyChannel(channelIndex);
    if (!WriteSmartGuardianCurveLocked(bank, channelIndex, startTempC, fullTempC, startPercent,
                                       isCpu ? 2 : 0, isCpu ? 4 : 3, err)) {
        RollbackChannelsLocked(bank, pre, { channelIndex });
        _channelCacheValid = false;
        return false;
    }
    _lastChannelSyncTick = GetTickCount64();
    return true;
}

void SuperIoFanController::RestoreSafeOnExit() {
    std::lock_guard<std::mutex> lk(_lock);
    std::string err;
    if (!_initialized && !EnsureInitializedLocked(err)) return;

    BusLockGuard isa;
    if (!_wmi.AcquireIsaLock(isa, 1500, err)) return;
    EcBankSession bank{ *this };
    if (!bank.Enter(err)) return;

    for (int i = 0; i < 6; i++) {
        uint8_t ctrl = 0;
        if (!bank.Select(0, err) || !ReadEc(kPwmCtrl[i], ctrl, err)) continue;
        if ((ctrl & 0x80) != 0) continue; // already autonomous hardware curve
        if (_hasTrustedBiosBaseline && (_biosBaseline[i].pwmCtrl & 0x80) != 0) {
            RestoreSingleChannelLocked(bank, i, _biosBaseline[i], err);
        } else {
            bool isCpu = IsCriticalAutonomousOnlyChannel(i);
            const ProfilePreset p = GetRecommendedPreset("standard", i);
            WriteSmartGuardianCurveLocked(bank, i, p.startTempC, p.fullTempC, p.startPercent,
                                          isCpu ? 2 : 0, p.deltaC, err);
        }
    }
}

} // namespace checore
