#include "hardware/it5702_rgb.hpp"
#include "core/util.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace checore {

static void WriteU32LE(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void WriteU16LE(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

void It5702RgbController::InvalidateCacheLocked() {
    _cachedHandle.Reset();
    _cachedPath.clear();
    _cachedPid = 0;
    _identityVerified = false;
    _hasLastApplied = false;
}

bool It5702RgbController::SetFeatureRetry(HANDLE h, const uint8_t pkt[64]) {
    if (hid::SetFeature(h, pkt, 64)) return true;
    Sleep(10);
    return hid::SetFeature(h, pkt, 64);
}

HANDLE It5702RgbController::EnsureHandleLocked(std::string& err) {
    err.clear();
    if (_cachedHandle.Valid() && !_cachedPath.empty()) return _cachedHandle.Get();
    if (!_cachedPath.empty()) {
        UniqueHandle h = hid::OpenSync(_cachedPath);
        if (h.Valid()) { _cachedHandle = std::move(h); return _cachedHandle.Get(); }
        InvalidateCacheLocked();
    }

    auto devs = hid::EnumerateByVid(kIteVid);
    for (const auto& d : devs) {
        if ((d.productId == 0x5702 || d.productId == 0x5701) &&
            d.usagePage == kTargetUsagePage &&
            d.usage == kTargetUsage &&
            d.featureReportLength == kReportLen) {
            UniqueHandle h = hid::OpenSync(d.path);
            if (!h.Valid()) continue;
            _cachedPath = d.path;
            _cachedPid = d.productId;
            _identityVerified = false;
            _cachedHandle = std::move(h);
            return _cachedHandle.Get();
        }
    }
    err = "未检测到技嘉主板 IT5701/IT5702 HID 控制器";
    return nullptr;
}

bool It5702RgbController::QueryFirmwareLocked(HANDLE h, uint8_t resp[64], std::string& err) {
    err.clear();
    for (int attempt = 0; attempt < 4; attempt++) {
        uint8_t req[64] = {};
        req[0] = kReportId;
        req[1] = 0x60;
        if (!hid::SetFeature(h, req, 64)) {
            err = "IT5701 SetFeature(0xCC, 0x60) 失败";
            Sleep(15);
            continue;
        }

        std::memset(resp, 0, 64);
        resp[0] = kReportId;
        if (!hid::GetFeature(h, resp, 64)) {
            err = "IT5701 GetFeature(0xCC) 失败";
            Sleep(15);
            continue;
        }

        if (resp[0] == kReportId && resp[12] == 'I' && resp[13] == 'T') {
            _identityVerified = true;
            err.clear();
            return true;
        }
        err = "IT5701 固件响应签名不匹配（可能与 GCC 争用总线）";
        Sleep(25);
    }
    return false;
}

It5702Info It5702RgbController::Probe() {
    It5702Info info;
    std::lock_guard<std::mutex> lk(_ioLock);
    _hasLastApplied = false;
    std::string err;
    HANDLE h = EnsureHandleLocked(err);
    if (!h) {
        info.error = err;
        return info;
    }

    uint8_t resp[64] = {};
    if (!QueryFirmwareLocked(h, resp, err)) {
        InvalidateCacheLocked();
        info.connected = false;
        info.error = err;
        return info;
    }

    info.connected = true;
    info.devicePath = _cachedPath;
    info.productId = _cachedPid;
    info.stripDetectMask = resp[3];

    char fw[32];
    std::snprintf(fw, sizeof(fw), "%u.%u.%u.%u", resp[4], resp[5], resp[6], resp[7]);
    info.firmwareVersion = fw;

    std::string prod;
    for (int i = 12; i < 40 && resp[i] != 0; i++) {
        if (resp[i] >= 0x20 && resp[i] <= 0x7E) prod.push_back((char)resp[i]);
    }
    info.productString = TrimAscii(prod);

    uint32_t chipId = (uint32_t)resp[56] | ((uint32_t)resp[57] << 8) | ((uint32_t)resp[58] << 16) | ((uint32_t)resp[59] << 24);
    char cid[16];
    std::snprintf(cid, sizeof(cid), "0x%08X", chipId);
    info.chipIdHex = cid;
    return info;
}

static void ComputeTimings(RgbEffectMode mode, int spd, uint16_t& t0, uint16_t& t1, uint16_t& t2) {
    int s = std::max(1, std::min(6, spd));
    switch (mode) {
        case RgbEffectMode::Pulse:
            t0 = (uint16_t)(2200 - s * 280);
            t1 = (uint16_t)(2200 - s * 280);
            t2 = (uint16_t)(900 - s * 100);
            break;
        case RgbEffectMode::Flash:
        case RgbEffectMode::DoubleFlash:
            t0 = (uint16_t)(450 - s * 55);
            t1 = (uint16_t)(450 - s * 55);
            t2 = (uint16_t)(1200 - s * 140);
            break;
        case RgbEffectMode::ColorCycle:
        case RgbEffectMode::Wave:
        case RgbEffectMode::Meteor:
            t0 = (uint16_t)(1800 - s * 240);
            t1 = (uint16_t)(1800 - s * 240);
            t2 = (uint16_t)(1200 - s * 150);
            break;
        default:
            t0 = 0x0200;
            t1 = 0x0200;
            t2 = 0x0000;
            break;
    }
}

bool It5702RgbController::SetAllZones(RgbEffectMode mode, uint8_t r, uint8_t g, uint8_t b,
                                      int brightnessPct, int speedLevel, bool saveToFlash,
                                      bool& flashSaved, std::string& err) {
    flashSaved = false;
    err.clear();
    std::lock_guard<std::mutex> lk(_ioLock);

    int bri = std::max(0, std::min(100, brightnessPct));
    int spd = std::max(1, std::min(6, speedLevel));
    bool isOff = (mode == RgbEffectMode::Off) || (bri == 0);
    uint8_t hwMode = isOff ? 1 : (uint8_t)mode;
    uint8_t effBri = isOff ? 0 : (uint8_t)bri;
    uint32_t dwColor0 = isOff ? 0u : (((uint32_t)r << 16) | ((uint32_t)g << 8) | b);

    uint16_t t0, t1, t2;
    ComputeTimings(isOff ? RgbEffectMode::Off : mode, spd, t0, t1, t2);

    if (!saveToFlash && _hasLastApplied && _cachedHandle.Valid() &&
        _lastHwMode == hwMode && _lastBri == effBri && _lastColor == dwColor0 &&
        _lastT0 == t0 && _lastT1 == t1 && _lastT2 == t2) {
        return true; // identical state already applied — zero USB HID traffic!
    }

    HANDLE h = EnsureHandleLocked(err);
    if (!h) return false;

    if (!_identityVerified) {
        uint8_t probeResp[64] = {};
        if (!QueryFirmwareLocked(h, probeResp, err)) {
            InvalidateCacheLocked();
            return false;
        }
    }

    for (int z = 0; z < kZoneCount; z++) {
        uint8_t pkt[64] = {};
        pkt[0] = kReportId;
        pkt[1] = (uint8_t)(0x20 + z);
        WriteU32LE(pkt + 2, 1u << z);
        WriteU32LE(pkt + 6, 0u);
        pkt[10] = 0;
        pkt[11] = hwMode;
        pkt[12] = effBri;
        pkt[13] = 0;
        WriteU32LE(pkt + 14, dwColor0);
        WriteU32LE(pkt + 18, 0u);
        WriteU16LE(pkt + 22, t0);
        WriteU16LE(pkt + 24, t1);
        WriteU16LE(pkt + 26, t2);
        WriteU16LE(pkt + 28, 0);
        pkt[30] = (hwMode == (uint8_t)RgbEffectMode::ColorCycle) ? 7 : 0;
        pkt[31] = (hwMode == (uint8_t)RgbEffectMode::DoubleFlash) ? 2 : 1;

        if (!SetFeatureRetry(h, pkt)) {
            InvalidateCacheLocked();
            err = "写入主板灯区失败";
            return false;
        }
    }

    uint8_t apply[64] = {};
    apply[0] = kReportId;
    apply[1] = 0x28;
    apply[2] = 0xFF;
    apply[3] = 0x00;
    if (!SetFeatureRetry(h, apply)) {
        InvalidateCacheLocked();
        err = "IT5701 Apply(0x28) 失败";
        return false;
    }

    _hasLastApplied = true;
    _lastHwMode = hwMode;
    _lastBri = effBri;
    _lastColor = dwColor0;
    _lastT0 = t0;
    _lastT1 = t1;
    _lastT2 = t2;

    if (saveToFlash) {
        uint8_t save[64] = {};
        save[0] = kReportId;
        save[1] = 0x5E;
        if (!SetFeatureRetry(h, save)) {
            InvalidateCacheLocked();
            err = "灯效已应用，但写入主板闪存 Save(0x5E) 失败";
            return false;
        }
        flashSaved = true;
    }
    return true;
}

RgbEffectMode It5702RgbController::ParseModeName(const std::string& name) {
    std::string lo = ToLowerAscii(TrimAscii(name));
    if (lo == "off") return RgbEffectMode::Off;
    if (lo == "pulse" || lo == "breath") return RgbEffectMode::Pulse;
    if (lo == "flash") return RgbEffectMode::Flash;
    if (lo == "doubleflash" || lo == "dflash") return RgbEffectMode::DoubleFlash;
    if (lo == "colorcycle" || lo == "cycle") return RgbEffectMode::ColorCycle;
    if (lo == "meteor") return RgbEffectMode::Meteor;
    if (lo == "wave" || lo == "rainbow") return RgbEffectMode::Wave;
    return RgbEffectMode::Static;
}

std::string It5702RgbController::MapMbModeToRamMode(const std::string& mbMode) {
    std::string lo = ToLowerAscii(TrimAscii(mbMode));
    if (lo == "off") return "Off";
    if (lo == "pulse" || lo == "breath") return "Pulse";
    if (lo == "flash" || lo == "doubleflash") return "Flash";
    if (lo == "colorcycle" || lo == "cycle") return "ColorCycle";
    if (lo == "wave" || lo == "meteor" || lo == "rainbow") return "Rainbow";
    return "Static";
}

} // namespace checore
