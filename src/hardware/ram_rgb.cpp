#include "hardware/ram_rgb.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace checore {

bool RamRgbController::IsVerifiedV2Signature(const std::string& name) {
    std::string lo = ToLowerAscii(name);
    return lo.rfind("auda0-e6k5", 0) == 0 || lo.rfind("auma0-e6k5", 0) == 0;
}

bool RamRgbController::GuardAllowedEneWrite(const RamDimmDevice& d, uint16_t startReg, size_t len, std::string& err) {
    if (d.gsaBus != kTargetBus || d.addr7 < 0x70 || d.addr7 > 0x77 || !IsVerifiedV2Signature(d.chipName)) {
        err = "安全拦截：拒绝向未核验的 SMBus 设备写入";
        return false;
    }
    if (!AcpiWmiBridge::GuardSafeSmbusWriteAddress(d.addr7, err)) return false;
    if (len == 0 || len > 32) { err = "安全拦截：非法 ENE 写入长度"; return false; }

    int endReg = (int)startReg + (int)len - 1;
    bool isCtrl = (startReg == REG_MODE || startReg == REG_EFFECT || startReg == REG_SPEED
                   || startReg == REG_DIRECTION || startReg == REG_APPLY_V2) && len == 1;
    bool isDirect = startReg >= REG_COLORS_DIRECT_V2 && endReg < REG_COLORS_DIRECT_V2 + kMaxVerifiedV2Leds * 3;
    bool isEffect = startReg >= REG_COLORS_EFFECT_V2 && endReg < REG_COLORS_EFFECT_V2 + kMaxVerifiedV2Leds * 3;
    if (!isCtrl && !isDirect && !isEffect) {
        err = "安全拦截：禁止写入白名单外的 ENE 寄存器";
        return false;
    }
    return true;
}

bool RamRgbController::GsaEneReadRegLocked(uint8_t bus, uint8_t addr7, uint16_t reg16, uint8_t readCmd, uint8_t& value) {
    std::string ignored;
    if (!_wmi.SmbWriteWordOk(bus, addr7, 0x00, SwapBytes(reg16), ignored))
        return false;
    return _wmi.SmbReadByteOk(bus, addr7, readCmd, value, ignored);
}

bool RamRgbController::GsaEneWriteRegLocked(const RamDimmDevice& d, uint16_t reg16, uint8_t value, std::string& err) {
    if (!GuardAllowedEneWrite(d, reg16, 1, err)) return false;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (_wmi.SmbWriteWordOk(d.gsaBus, d.addr7, 0x00, SwapBytes(reg16), err) &&
            _wmi.SmbWriteByteOk(d.gsaBus, d.addr7, 0x01, value, err)) {
            return true;
        }
        Sleep(2);
    }
    if (err.empty()) err = "ENE SMBus 写入失败";
    return false;
}

bool RamRgbController::GsaEneWriteChunkedLocked(const RamDimmDevice& d, uint16_t baseReg, const uint8_t* buf, size_t len, std::string& err) {
    if (!GuardAllowedEneWrite(d, baseReg, len, err)) return false;
    // Byte-by-byte SMBWriteWord(0x00, reg) + SMBWriteByte(0x01, val): avoids GSA1 SMBBlockWrite 4-byte length prefix mismatch
    for (size_t i = 0; i < len; i++) {
        if (!GsaEneWriteRegLocked(d, (uint16_t)(baseReg + i), buf[i], err))
            return false;
    }
    return true;
}

bool RamRgbController::TryIdentifyVerifiedV2(uint8_t bus, uint8_t addr7, std::string& chipName, int& ledCount, uint8_t& usedReadCmd, std::string& dbg) {
    chipName.clear();
    ledCount = 8;
    usedReadCmd = 0x81;

    // Acquire SMBus lock once per slot; if byte 0 NACKs on SMBWriteWord, slot is empty (skip 0x80 retry!)
    BusLockGuard smbus;
    std::string lockErr;
    if (!_wmi.AcquireSmbusLock(smbus, 1500, lockErr)) return false;

    const uint8_t readCmds[2] = { 0x81, 0x80 };
    for (uint8_t rcmd : readCmds) {
        uint8_t raw[16] = {};
        std::string ignored;
        if (!_wmi.SmbWriteWordOk(bus, addr7, 0x00, SwapBytes(REG_DEVICE_NAME), ignored)) {
            return false; // address NACKed — no ENE device at this slot!
        }
        if (!_wmi.SmbReadByteOk(bus, addr7, rcmd, raw[0], ignored)) continue;
        bool ok = true;
        for (int i = 1; i < 16; i++) {
            if (!GsaEneReadRegLocked(bus, addr7, (uint16_t)(REG_DEVICE_NAME + i), rcmd, raw[i])) {
                ok = false;
                break;
            }
        }
        if (!ok) continue;

        std::string s;
        for (int i = 0; i < 16; i++) {
            if (raw[i] >= 0x20 && raw[i] <= 0x7E) s.push_back((char)raw[i]);
        }
        s = TrimAscii(s);
        char note[96];
        std::snprintf(note, sizeof(note), "GSA(b%u,0x%02X,c0x%02X)='%s'; ", bus, addr7, rcmd, s.c_str());
        dbg += note;

        if (IsVerifiedV2Signature(s)) {
            chipName = s;
            usedReadCmd = rcmd;
            uint8_t cfg = 0;
            if (GsaEneReadRegLocked(bus, addr7, REG_LED_COUNT, rcmd, cfg) &&
                cfg >= 1 && cfg <= kMaxVerifiedV2Leds) {
                ledCount = cfg;
            }
            return true;
        }
    }
    return false;
}

std::vector<RamDimmDevice> RamRgbController::ScanEneDimmsLocked() {
    std::vector<RamDimmDevice> found;
    std::string dbg;
    for (uint8_t addr7 = 0x70; addr7 <= 0x77; addr7++) {
        std::string name;
        int leds = 8;
        uint8_t rcmd = 0x81;
        if (TryIdentifyVerifiedV2(kTargetBus, addr7, name, leds, rcmd, dbg)) {
            RamDimmDevice d;
            d.transport = "GSA1:Bus2";
            d.gsaBus = kTargetBus;
            d.addr7 = addr7;
            d.chipName = name;
            d.ledCount = leds;
            d.readCmd = rcmd;
            found.push_back(std::move(d));
        }
    }
    _lastDebug = dbg;
    return found;
}

RamRgbSnapshot RamRgbController::Probe(bool forceRescan) {
    RamRgbSnapshot snap;
    std::lock_guard<std::mutex> lk(_lock);
    if (!_wmi.Connect()) {
        snap.available = false;
        snap.error = _wmi.LastError();
        if (snap.error.empty()) snap.error = "需要管理员权限访问 BIOS SMBus 接口";
        return snap;
    }

    if (!_scanned || forceRescan) {
        _cachedDimms = ScanEneDimmsLocked();
        _scanned = true;
        if (forceRescan) _hasLastApplied = false;
    }

    snap.dimms = _cachedDimms;
    snap.available = !snap.dimms.empty();
    snap.debugNote = _lastDebug;
    if (snap.available) {
        std::string addrs;
        for (size_t i = 0; i < snap.dimms.size(); i++) {
            char b[12];
            std::snprintf(b, sizeof(b), "%s0x%02X", i > 0 ? "/" : "", snap.dimms[i].addr7);
            addrs += b;
        }
        char sum[128];
        std::snprintf(sum, sizeof(sum), "%zu 条内存 (%s · %s)",
                      snap.dimms.size(), snap.dimms[0].chipName.c_str(), addrs.c_str());
        snap.summary = sum;
    } else {
        snap.summary = "未检测到已核验的 ENE 6K5830 内存";
    }
    return snap;
}

bool RamRgbController::ApplySingleDimm(const RamDimmDevice& d, uint8_t eneEffect, uint8_t eneSpeed,
                                       uint8_t sr, uint8_t sg, uint8_t sb, std::string& failStage) {
    failStage.clear();
    int leds = std::max(1, std::min(kMaxVerifiedV2Leds, d.ledCount));
    uint8_t colorBuf[kMaxVerifiedV2Leds * 3];
    const size_t colorLen = (size_t)(leds * 3);
    for (int i = 0; i < leds; i++) {
        // Verified ENE DRAM wire color order: R, B, G
        colorBuf[(size_t)(i * 3 + 0)] = sr;
        colorBuf[(size_t)(i * 3 + 1)] = sb;
        colorBuf[(size_t)(i * 3 + 2)] = sg;
    }

    BusLockGuard smbus;
    std::string err;
    if (!_wmi.AcquireSmbusLock(smbus, 2500, err)) { failStage = "Lock:" + err; return false; }

    if (!_hasLastApplied || _lastEffect != eneEffect || _lastSpeed != eneSpeed) {
        if (!GsaEneWriteRegLocked(d, REG_MODE, 0x00, err)) { failStage = "Mode"; return false; }
        if (!GsaEneWriteRegLocked(d, REG_EFFECT, eneEffect, err)) { failStage = "Effect"; return false; }
        if (!GsaEneWriteRegLocked(d, REG_SPEED, eneSpeed, err)) { failStage = "Speed"; return false; }
        if (!GsaEneWriteRegLocked(d, REG_DIRECTION, 0x00, err)) { failStage = "Dir"; return false; }
    }
    if (!GsaEneWriteChunkedLocked(d, REG_COLORS_EFFECT_V2, colorBuf, colorLen, err)) { failStage = "EffColors"; return false; }

    if (eneEffect == 0x00 || eneEffect == 0x01) {
        if (!GsaEneWriteChunkedLocked(d, REG_COLORS_DIRECT_V2, colorBuf, colorLen, err)) { failStage = "DirColors"; return false; }
    }

    if (!GsaEneWriteRegLocked(d, REG_APPLY_V2, 0x01, err)) { failStage = "Apply"; return false; }
    return true;
}

bool RamRgbController::ApplyAllDimms(const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                                     int brightnessPct, int speedLevel, std::string& err) {
    err.clear();
    std::lock_guard<std::mutex> lk(_lock);
    if (!_wmi.Connect()) {
        err = _wmi.LastError();
        if (err.empty()) err = "无法连接 BIOS SMBus 接口";
        return false;
    }
    if (!_scanned || _cachedDimms.empty()) {
        _cachedDimms = ScanEneDimmsLocked();
        _scanned = true;
    }
    if (_cachedDimms.empty()) {
        err = "未检测到已核验的 ENE 6K5830 内存条";
        return false;
    }

    int bri = std::max(0, std::min(100, brightnessPct));
    int spd = std::max(1, std::min(5, speedLevel));
    uint8_t eneSpeed = (uint8_t)(5 - spd);

    std::string lo = ToLowerAscii(TrimAscii(modeName));
    bool isOff = (bri == 0) || (lo == "off");
    uint8_t eneEffect = 0x01;
    if (isOff) eneEffect = 0x00;
    else if (lo == "pulse") eneEffect = 0x02;
    else if (lo == "flash") eneEffect = 0x03;
    else if (lo == "colorcycle") eneEffect = 0x04;
    else if (lo == "rainbow") eneEffect = 0x05;

    uint8_t sr = isOff ? 0 : (uint8_t)std::lround(r * bri / 100.0);
    uint8_t sg = isOff ? 0 : (uint8_t)std::lround(g * bri / 100.0);
    uint8_t sb = isOff ? 0 : (uint8_t)std::lround(b * bri / 100.0);

    if (_hasLastApplied && _lastEffect == eneEffect && _lastSpeed == eneSpeed &&
        _lastR == sr && _lastG == sg && _lastB == sb) {
        return true; // identical RAM lighting state — zero SMBus traffic!
    }

    std::string failures;
    for (size_t di = 0; di < _cachedDimms.size(); ++di) {
        const auto& d = _cachedDimms[di];
        std::string stage;
        if (!ApplySingleDimm(d, eneEffect, eneSpeed, sr, sg, sb, stage)) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%s0x%02X:%s", failures.empty() ? "" : ", ", d.addr7, stage.c_str());
            failures += buf;
        }
        if (di + 1 < _cachedDimms.size()) Sleep(2);
    }

    if (failures.empty()) {
        _hasLastApplied = true;
        _lastEffect = eneEffect;
        _lastSpeed = eneSpeed;
        _lastR = sr; _lastG = sg; _lastB = sb;
        return true;
    }
    _hasLastApplied = false;
    err = "内存写失败 (" + failures + ")";
    return false;
}

JsonValue RamRgbController::ReadRegsSnapshotLocked(const std::vector<RamDimmDevice>& dimms) {
    JsonValue list = JsonValue::MakeArray();
    for (const auto& d : dimms) {
        JsonValue item = JsonValue::MakeObject();
        char hx[16];
        std::snprintf(hx, sizeof(hx), "0x%02X", d.addr7);
        item.Set("addr7", JsonValue::MakeString(hx));
        item.Set("chip", JsonValue::MakeString(d.chipName));
        item.Set("leds", JsonValue::MakeInt(d.ledCount));

        BusLockGuard smbus;
        std::string lockErr;
        if (_wmi.AcquireSmbusLock(smbus, 2000, lockErr)) {
            auto hexByte = [](uint8_t v) { char b[8]; std::snprintf(b, sizeof(b), "0x%02X", v); return std::string(b); };
            uint8_t m = 0, e = 0, s = 0, dir = 0;
            if (GsaEneReadRegLocked(d.gsaBus, d.addr7, REG_MODE, d.readCmd, m)) item.Set("reg8020_mode", JsonValue::MakeString(hexByte(m)));
            if (GsaEneReadRegLocked(d.gsaBus, d.addr7, REG_EFFECT, d.readCmd, e)) item.Set("reg8021_eff", JsonValue::MakeString(hexByte(e)));
            if (GsaEneReadRegLocked(d.gsaBus, d.addr7, REG_SPEED, d.readCmd, s)) item.Set("reg8022_spd", JsonValue::MakeString(hexByte(s)));
            if (GsaEneReadRegLocked(d.gsaBus, d.addr7, REG_DIRECTION, d.readCmd, dir)) item.Set("reg8023_dir", JsonValue::MakeString(hexByte(dir)));

            auto read6 = [&](uint16_t base) {
                std::string out;
                for (int i = 0; i < 6; i++) {
                    uint8_t v = 0;
                    GsaEneReadRegLocked(d.gsaBus, d.addr7, (uint16_t)(base + i), d.readCmd, v);
                    char b[6];
                    std::snprintf(b, sizeof(b), "%s%02X", i > 0 ? "-" : "", v);
                    out += b;
                }
                return out;
            };
            item.Set("reg8100_6b", JsonValue::MakeString(read6(REG_COLORS_DIRECT_V2)));
            item.Set("reg8160_6b", JsonValue::MakeString(read6(REG_COLORS_EFFECT_V2)));
        } else {
            item.Set("readErr", JsonValue::MakeString(lockErr));
        }
        list.Push(std::move(item));
    }
    return list;
}

JsonValue RamRgbController::DiagnoseAndTestApply(const std::string& hexColor, int brightnessPct) {
    JsonValue result = JsonValue::MakeObject();
    RamRgbSnapshot snap = Probe(true);
    result.Set("probeAvailable", JsonValue::MakeBool(snap.available));
    result.Set("probeSummary", JsonValue::MakeString(snap.summary));
    result.Set("probeError", snap.error.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(snap.error));
    result.Set("probeDebug", JsonValue::MakeString(snap.debugNote));
    if (!snap.available) return result;

    {
        std::lock_guard<std::mutex> lk(_lock);
        result.Set("before", ReadRegsSnapshotLocked(snap.dimms));
    }
    uint8_t r = 255, g = 255, b = 255;
    AppConfig::ParseHexRgb(hexColor, r, g, b);
    std::string applyErr;
    bool ok = ApplyAllDimms("Static", r, g, b, brightnessPct, 3, applyErr);
    result.Set("applyOk", JsonValue::MakeBool(ok));
    result.Set("applyError", applyErr.empty() ? JsonValue::MakeNull() : JsonValue::MakeString(applyErr));
    {
        std::lock_guard<std::mutex> lk(_lock);
        result.Set("after", ReadRegsSnapshotLocked(snap.dimms));
    }
    return result;
}

} // namespace checore
