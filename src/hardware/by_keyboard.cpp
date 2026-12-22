#include "hardware/by_keyboard.hpp"
#include "core/util.hpp"
#include <setupapi.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

namespace checore {

namespace {

constexpr wchar_t kKeyboardMutexName[] = L"Local\\CheCore_Keyboard_Hid_Mutex";
constexpr uint8_t kCmdSetLed = 0x04;
constexpr uint8_t kCmdIdentity = 0x05;
constexpr uint8_t kCmdStatus = 0x07;
constexpr uint8_t kCmdSetPalette = 0x09;
constexpr uint8_t kCmdReadLed = 0x44;
constexpr uint8_t kCmdReadPalette = 0x49;

constexpr uint8_t kWiredReportId = 0x06;
constexpr size_t kWiredFeatureLen = 520;
constexpr uint8_t kWiredReadLed = 0x84;
constexpr uint8_t kWiredWriteLed = 0x04;
constexpr uint8_t kWiredReadPalette = 0x8A;
constexpr uint8_t kWiredWritePalette = 0x0A;

constexpr size_t kChunkMax = 14;
constexpr size_t kPaletteCount = 23;
constexpr size_t kPaletteColors = 7;

struct ScopedKeyboardMutex {
    UniqueHandle h;
    bool locked = false;
    explicit ScopedKeyboardMutex(DWORD timeoutMs = 2500) {
        h.Reset(CreateMutexW(nullptr, FALSE, kKeyboardMutexName));
        if (!h.Valid()) return;
        DWORD wr = WaitForSingleObject(h.Get(), timeoutMs);
        locked = (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED);
    }
    ~ScopedKeyboardMutex() {
        if (locked && h.Valid()) ReleaseMutex(h.Get());
    }
    explicit operator bool() const { return locked; }
};

void DrainInput(HANDLE h) {
    hid::FlushQueue(h);
}

bool WiredReadBlock(HANDLE h, uint8_t cmd, uint8_t* out, size_t len) {
    if (len > 512) return false;
    std::array<uint8_t, kWiredFeatureLen> req{};
    req[0] = kWiredReportId;
    req[1] = cmd;
    req[2] = 0;
    req[3] = 0;
    req[4] = 1;
    req[5] = 0;
    req[6] = static_cast<uint8_t>(len & 0xFF);
    req[7] = static_cast<uint8_t>((len >> 8) & 0xFF);
    if (!hid::SetFeature(h, req.data(), req.size())) return false;
    Sleep(25);
    std::array<uint8_t, kWiredFeatureLen> rep{};
    rep[0] = kWiredReportId;
    if (!hid::GetFeature(h, rep.data(), rep.size())) return false;
    if (rep[0] != kWiredReportId || rep[1] != cmd) return false;
    std::memcpy(out, rep.data() + 8, len);
    return true;
}

bool WiredWriteBlock(HANDLE h, uint8_t cmd, const uint8_t* data, size_t len) {
    if (len > 512) return false;
    std::array<uint8_t, kWiredFeatureLen> req{};
    req[0] = kWiredReportId;
    req[1] = cmd;
    req[2] = 0;
    req[3] = 0;
    req[4] = 1;
    req[5] = 0;
    req[6] = static_cast<uint8_t>(len & 0xFF);
    req[7] = static_cast<uint8_t>((len >> 8) & 0xFF);
    std::memcpy(req.data() + 8, data, len);
    return hid::SetFeature(h, req.data(), req.size());
}

std::string FormatRgbHex(uint8_t r, uint8_t g, uint8_t b) {
    char buf[10];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return std::string(buf);
}

bool ContainsAsciiICase(const std::wstring& hay, const wchar_t* needle) {
    const size_t nLen = std::wcslen(needle);
    if (nLen == 0 || hay.size() < nLen) return false;
    auto lower = [](wchar_t c) { return (c >= L'A' && c <= L'Z') ? wchar_t(c - L'A' + L'a') : c; };
    for (size_t i = 0; i + nLen <= hay.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < nLen; ++j) {
            if (lower(hay[i + j]) != lower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

} // namespace

uint8_t ByKeyboardClient::Checksum(std::span<const uint8_t> packet19) {
    uint32_t sum = 0;
    const size_t n = std::min<size_t>(packet19.size(), kPacketLen - 1);
    for (size_t i = 0; i < n; ++i) sum += packet19[i];
    return static_cast<uint8_t>(sum & 0xFFu);
}

std::array<uint8_t, ByKeyboardClient::kPacketLen> ByKeyboardClient::BuildPacket(
    uint8_t cmd, uint8_t total, uint8_t index, uint8_t sub, std::span<const uint8_t> chunk) {
    std::array<uint8_t, kPacketLen> p{};
    const size_t len = std::min<size_t>(chunk.size(), kChunkMax);
    p[0] = kReportId;
    p[1] = cmd;
    p[2] = total;
    p[3] = index;
    p[4] = static_cast<uint8_t>(((sub & 0x0Fu) << 4) | (len & 0x0Fu));
    if (len > 0) std::memcpy(p.data() + 5, chunk.data(), len);
    p[19] = Checksum(std::span<const uint8_t>(p.data(), 19));
    return p;
}

KeyboardIdentity ByKeyboardClient::DecodeIdentityReply(std::span<const uint8_t> packet20) {
    KeyboardIdentity id;
    if (packet20.size() < kPacketLen) return id;
    if (packet20[0] != kReportId || packet20[1] != kCmdIdentity) return id;
    if (packet20[2] != 1 || packet20[3] != 0) return id;
    if (packet20[19] != Checksum(packet20.first(19))) return id;
    const uint8_t payloadLen = packet20[4] & 0x0Fu;
    if (payloadLen < 6) return id;

    bool allZero = true;
    for (size_t i = 0; i < 6; ++i) {
        id.modelCode[i] = packet20[5 + i];
        if (id.modelCode[i] != 0) allZero = false;
    }
    if (allZero) return {};

    bool isB87 = true;
    for (size_t i = 0; i < 6; ++i) {
        if (id.modelCode[i] != kIlovbeeB87Model[i]) {
            isB87 = false;
            break;
        }
    }
    if (isB87) {
        id.family = KeyboardFamily::IlovbeeB87;
        id.finish = KeyboardFinish::BeeForest;
    }
    if (payloadLen >= 10) {
        const uint8_t verHi = packet20[13];
        const uint8_t verLo = packet20[14];
        if (verHi || verLo) {
            char fw[16];
            std::snprintf(fw, sizeof(fw), "%u.%u", unsigned(verHi >> 4), unsigned(verHi & 0x0Fu));
            id.firmwareVersion = fw;
        }
    }
    return id;
}

bool ByKeyboardClient::ValidateLedConfig(std::span<const uint8_t> cfg, bool expectWireless) {
    if (cfg.size() != kLedConfigLen) return false;
    if (cfg[126] != 0x5Au || cfg[127] != 0xA5u) return false;
    // Byte 14 separates the wireless (0x01) and wired (0x00) config blocks.
    // Never write a block across transports.
    return cfg[14] == (expectWireless ? 0x01u : 0x00u);
}

bool ByKeyboardClient::ValidatePalette(std::span<const uint8_t> pal) {
    return pal.size() == kPaletteLen;
}

int ByKeyboardClient::ParseModeToEffectId(const std::string& modeName) {
    const std::string lo = ToLowerAscii(TrimAscii(modeName));
    if (lo == "off") return 0;
    if (lo == "static") return 1;
    if (lo == "pulse" || lo == "breathing" || lo == "breath") return 2;
    if (lo == "colorcycle" || lo == "cycle" || lo == "spectrum" || lo == "rainbow") return 3;
    if (lo == "wave") return 6;
    if (lo == "reactive" || lo == "reaction") return 12;
    if (lo == "flash") return 17;
    return 1;
}

std::string ByKeyboardClient::EffectIdToModeName(int effectId) {
    switch (effectId) {
    case 0:
        return "Off";
    case 1:
        return "Static";
    case 2:
        return "Pulse";
    case 3:
        return "ColorCycle";
    case 6:
        return "Wave";
    case 12:
        return "Reactive";
    case 17:
        return "Flash";
    default:
        return "Static";
    }
}

int ByKeyboardClient::PercentToHwBrightness(int percent) {
    if (percent <= 0) return 0;
    return std::clamp((percent + 24) / 25, 1, 4);
}

int ByKeyboardClient::HwBrightnessToPercent(int hwBri) {
    return std::clamp(hwBri, 0, 4) * 25;
}

int ByKeyboardClient::SpeedToHwSpeed(int speed1to5) {
    return std::clamp(speed1to5 - 1, 0, 4);
}

bool ByKeyboardClient::DecodeLedConfig(std::span<const uint8_t> cfg, std::span<const uint8_t> pal,
                                       KeyboardSnapshot& out) {
    if (cfg.size() != kLedConfigLen || cfg[126] != 0x5Au || cfg[127] != 0xA5u) return false;
    out.hasLighting = true;
    out.hasSettings = true;

    const int eff = static_cast<int>(cfg[10]);
    out.effectId = eff;
    if (eff >= 1 && eff <= 20) {
        const size_t slotOff = 56u + static_cast<size_t>(eff) * 2u;
        out.brightness = std::clamp<int>(cfg[slotOff], 0, 4);
        out.speed = std::clamp<int>((cfg[slotOff + 1] >> 4) & 0x0Fu, 0, 4);
        out.colorSlot = static_cast<int>(cfg[slotOff + 1] & 0x0Fu);
    } else {
        out.brightness = 0;
        out.speed = 4;
        out.colorSlot = 0;
    }

    if (out.colorSlot >= 0 && out.colorSlot < int(kPaletteColors) && eff >= 0 && eff < int(kPaletteCount) &&
        pal.size() == kPaletteLen) {
        const size_t off = static_cast<size_t>(eff) * kPaletteColors * 3u + static_cast<size_t>(out.colorSlot) * 3u;
        out.activeColorHex = FormatRgbHex(pal[off], pal[off + 1], pal[off + 2]);
    } else if (out.colorSlot == 7) {
        out.activeColorHex = "#38BDF8";
    }

    out.winKeyLocked = cfg[15] != 0;
    out.sleepMinutes = static_cast<int>(cfg[24]) / 2;
    out.knobLightingMode = cfg[26] != 0;
    out.osMode = static_cast<int>(cfg[27]);
    return true;
}

bool ByKeyboardClient::PatchLedAndPalette(std::array<uint8_t, kLedConfigLen>& cfg,
                                          std::array<uint8_t, kPaletteLen>& pal, bool enabled,
                                          const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                                          int brightnessPercent, int speed1to5, bool& paletteChanged) {
    paletteChanged = false;
    if (cfg[126] != 0x5Au || cfg[127] != 0xA5u) return false;

    const int reqEff = ParseModeToEffectId(modeName);
    const int hwBri = (enabled && reqEff != 0) ? PercentToHwBrightness(brightnessPercent) : 0;
    const int hwSpd = SpeedToHwSpeed(speed1to5);

    // Turning lights off keeps a valid effect slot with brightness = 0 so
    // hardware state stays reversible and never writes an unsupported effect 0.
    int targetEff = reqEff;
    if (targetEff == 0) {
        targetEff = (cfg[10] >= 1 && cfg[10] <= 20) ? static_cast<int>(cfg[10]) : 1;
    }
    if (targetEff < 1 || targetEff > 20) targetEff = 1;

    cfg[9] = 0x00;
    cfg[10] = static_cast<uint8_t>(targetEff);

    const bool multicolor = (targetEff == 3 || targetEff == 6);
    const uint8_t colorSlot = multicolor ? 7u : 0u;
    const size_t slotOff = 56u + static_cast<size_t>(targetEff) * 2u;
    cfg[slotOff] = static_cast<uint8_t>(hwBri);
    cfg[slotOff + 1] = static_cast<uint8_t>(((hwSpd & 0x0Fu) << 4) | (colorSlot & 0x0Fu));

    if (!multicolor && hwBri > 0 && targetEff < int(kPaletteCount)) {
        const size_t palOff = static_cast<size_t>(targetEff) * kPaletteColors * 3u + static_cast<size_t>(colorSlot) * 3u;
        if (pal[palOff] != r || pal[palOff + 1] != g || pal[palOff + 2] != b) {
            pal[palOff] = r;
            pal[palOff + 1] = g;
            pal[palOff + 2] = b;
            paletteChanged = true;
        }
    }
    return true;
}

void ByKeyboardClient::WaitKeysQuiet(DWORD maxWaitMs) {
    const ULONGLONG deadline = GetTickCount64() + maxWaitMs;
    while (GetTickCount64() < deadline) {
        bool down = (GetAsyncKeyState(VK_RETURN) & 0x8000) != 0 || (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
        if (!down) return;
        Sleep(15);
    }
}

bool ByKeyboardClient::IsUserIdleBeyond(DWORD thresholdMs) {
    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (!GetLastInputInfo(&lii)) return false;
    const DWORD elapsed = GetTickCount() - lii.dwTime;
    return elapsed >= thresholdMs;
}

bool ByKeyboardClient::AcquireSession(bool forceRescan, HidSession& out, bool& receiverFound) {
    receiverFound = false;
    out = {};

    // 1. Wired USB-C takes priority if plugged in (258A:0199, 520-byte feature report 0x06)
    auto wiredList = hid::EnumerateByVid(kWiredVid);
    for (const auto& d : wiredList) {
        if (d.productId != kWiredPid || d.featureReportLength != kWiredFeatureLen) continue;
        UniqueHandle h = hid::OpenSync(d.path);
        if (!h.Valid()) continue;
        std::array<uint8_t, kLedConfigLen> probeCfg{};
        if (WiredReadBlock(h.Get(), kWiredReadLed, probeCfg.data(), probeCfg.size()) &&
            ValidateLedConfig(probeCfg, false)) {
            out.handle = std::move(h);
            out.path = d.path;
            out.isWired = true;
            receiverFound = true;
            return true;
        }
    }

    // 2. Cached 2.4G wireless receiver path fast open
    if (!forceRescan && !_cachedPath.empty()) {
        UniqueHandle h = hid::OpenOverlapped(_cachedPath);
        if (h.Valid()) {
            out.handle = std::move(h);
            out.path = _cachedPath;
            out.isWired = false;
            receiverFound = true;
            return true;
        }
        _cachedPath.clear();
        _hasCachedIdentity = false;
    }

    // 3. Enumerate 2.4G CompX receiver (3554:FA09, FF02:0002, 20-byte report 0x13)
    auto wirelessList = hid::EnumerateByVidOverlapped(kWirelessVid);
    for (const auto& d : wirelessList) {
        if (d.productId != kWirelessPid) continue;
        if (d.usagePage != 0xFF02 || d.usage != 0x0002) continue;
        if (d.inputReportLength != kPacketLen || d.outputReportLength != kPacketLen) continue;
        UniqueHandle h = hid::OpenOverlapped(d.path);
        if (!h.Valid()) continue;
        _cachedPath = d.path;
        out.handle = std::move(h);
        out.path = d.path;
        out.isWired = false;
        receiverFound = true;
        return true;
    }
    return false;
}

bool ByKeyboardClient::QueryIdentityLocked(HANDLE h, KeyboardIdentity& out) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) Sleep(40);
        DrainInput(h);
        auto req = BuildPacket(kCmdIdentity, 1, 0, 0, {});
        if (!hid::WriteReport(h, req.data(), req.size(), 300)) continue;
        uint8_t rx[kPacketLen]{};
        for (int i = 0; i < 6; ++i) {
            if (!hid::ReadReport(h, rx, sizeof(rx), i == 0 ? 320 : 80)) break;
            KeyboardIdentity decoded = DecodeIdentityReply(rx);
            if (decoded.family != KeyboardFamily::Unknown || decoded.modelCode[0] != 0) {
                out = std::move(decoded);
                return true;
            }
        }
    }
    return false;
}

bool ByKeyboardClient::QueryLinkOnlineLocked(HANDLE h, bool& online) {
    online = false;
    DrainInput(h);
    auto req = BuildPacket(kCmdStatus, 1, 0, 0, {});
    if (!hid::WriteReport(h, req.data(), req.size(), 400)) return false;
    uint8_t rx[kPacketLen]{};
    for (int i = 0; i < 6; ++i) {
        if (!hid::ReadReport(h, rx, sizeof(rx), i == 0 ? 450 : 120)) break;
        if (rx[0] == kReportId && rx[1] == kCmdStatus && rx[19] == Checksum(std::span<const uint8_t>(rx, 19)) &&
            (rx[4] & 0x0Fu) >= 1) {
            online = (rx[5] != 0);
            return true;
        }
    }
    return false;
}

bool ByKeyboardClient::ReadBlockLocked(HANDLE h, uint8_t readCmd, std::vector<uint8_t>& out, size_t expectedLen,
                                       int maxAttempts) {
    out.clear();
    const int attempts = std::clamp(maxAttempts, 1, 3);
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt > 0) Sleep(80);
        DrainInput(h);
        auto req = BuildPacket(readCmd, 1, 0, 0, {});
        if (!hid::WriteReport(h, req.data(), req.size(), 350)) continue;

        std::map<int, std::vector<uint8_t>> chunks;
        int total = -1;
        uint8_t rx[kPacketLen]{};
        for (int tries = 0; tries < 96; ++tries) {
            if (!hid::ReadReport(h, rx, sizeof(rx), tries == 0 ? 400 : 120)) break;
            if (rx[0] != kReportId || rx[1] != readCmd) continue;
            if (rx[19] != Checksum(std::span<const uint8_t>(rx, 19))) continue;
            if (rx[2] & 0x80u) break;
            total = static_cast<int>(rx[2] & 0x7Fu);
            const int idx = static_cast<int>(rx[3]);
            const int dlen = static_cast<int>(rx[4] & 0x0Fu);
            if (total <= 0 || idx >= total || dlen > int(kChunkMax)) continue;
            chunks[idx].assign(rx + 5, rx + 5 + dlen);
            if (static_cast<int>(chunks.size()) >= total) break;
        }
        if (total > 0 && static_cast<int>(chunks.size()) == total) {
            out.reserve(expectedLen);
            bool complete = true;
            for (int i = 0; i < total; ++i) {
                auto it = chunks.find(i);
                if (it == chunks.end()) {
                    complete = false;
                    break;
                }
                out.insert(out.end(), it->second.begin(), it->second.end());
            }
            if (complete && out.size() == expectedLen) return true;
            out.clear();
        }
    }
    return false;
}

bool ByKeyboardClient::WriteBlockLocked(HANDLE h, uint8_t writeCmd, std::span<const uint8_t> payload,
                                        std::string& err) {
    WaitKeysQuiet(200);
    DrainInput(h);
    const size_t nPkg = (payload.size() + kChunkMax - 1) / kChunkMax;
    if (nPkg == 0 || nPkg > 64) {
        err = "写入长度无效";
        return false;
    }
    for (size_t idx = 0; idx < nPkg; ++idx) {
        const size_t off = idx * kChunkMax;
        const size_t len = std::min(kChunkMax, payload.size() - off);
        auto pkt = BuildPacket(writeCmd, static_cast<uint8_t>(nPkg), static_cast<uint8_t>(idx), 0,
                               payload.subspan(off, len));
        bool acked = false;
        for (int retry = 0; retry < 2 && !acked; ++retry) {
            if (!hid::WriteReport(h, pkt.data(), pkt.size(), 450)) {
                err = "发送 HID 报文失败";
                return false;
            }
            uint8_t rx[kPacketLen]{};
            for (int r = 0; r < 10; ++r) {
                if (!hid::ReadReport(h, rx, sizeof(rx), 350)) break;
                if (rx[0] == kReportId && (rx[1] & 0x7Fu) == writeCmd && rx[3] == static_cast<uint8_t>(idx)) {
                    if ((rx[1] & 0x80u) || (rx[2] & 0x80u)) {
                        err = "键盘拒绝了配置包";
                        return false;
                    }
                    acked = true;
                    break;
                }
            }
        }
        if (!acked) {
            err = "键盘未响应写入确认";
            return false;
        }
        Sleep(15);
    }
    return true;
}

bool ByKeyboardClient::ReadBluetoothBattery(KeyboardSnapshot& out) {
    // Query Windows PnP battery property for paired Bluetooth LE B87 without COM/WinRT.
    static const DEVPROPKEY kPkeyBattery = {
        {0x104EA319, 0x6EE2, 0x4701, {0xBD, 0x47, 0x8D, 0xDB, 0xF4, 0x25, 0xBB, 0xE5}}, 2};
    static const DEVPROPKEY kPkeyName = {
        {0xB725F130, 0x47EF, 0x101A, {0xA5, 0xF1, 0x02, 0x60, 0x8C, 0x9E, 0xEB, 0xAC}}, 10};

    HDEVINFO info = SetupDiGetClassDevsW(nullptr, L"BTHLEDevice", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (info == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(info, i, &dev); ++i) {
        DEVPROPTYPE ptype = 0;
        wchar_t nameBuf[128]{};
        if (!SetupDiGetDevicePropertyW(info, &dev, &kPkeyName, &ptype, reinterpret_cast<PBYTE>(nameBuf),
                                       sizeof(nameBuf) - sizeof(wchar_t), nullptr, 0))
            continue;
        std::wstring nm(nameBuf);
        if (!ContainsAsciiICase(nm, L"b87") && !ContainsAsciiICase(nm, L"ilovbee")) continue;
        uint8_t pct = 0;
        if (SetupDiGetDevicePropertyW(info, &dev, &kPkeyBattery, &ptype, &pct, sizeof(pct), nullptr, 0) &&
            pct <= 100) {
            out.connected = true;
            out.isBluetooth = true;
            out.deviceName = "ilovbee B87";
            out.identity.family = KeyboardFamily::IlovbeeB87;
            out.identity.finish = KeyboardFinish::BeeForest;
            out.hasBattery = true;
            out.batteryPercent = static_cast<int>(pct);
            out.chargingState = ChargingState::Discharging;
            found = true;
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(info);
    return found;
}

KeyboardSnapshot ByKeyboardClient::ReadSnapshot(bool forceRescan, bool respectUserIdle) {
    // Do not send radio packets while the user is away: queries reset the
    // keyboard's wireless sleep timer and drain its battery.
    if (respectUserIdle && !forceRescan && _hasLastSnapshot && IsUserIdleBeyond(25000)) {
        KeyboardSnapshot cached = _lastSnapshot;
        if (cached.connected && !cached.isWired) cached.asleep = true;
        return cached;
    }

    KeyboardSnapshot snap;
    ScopedKeyboardMutex guard;
    if (!guard) {
        snap.lastError = "键盘总线忙";
        return snap;
    }

    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(forceRescan, sess, receiverFound)) {
        // Fallback: check if B87 is currently connected over Bluetooth LE.
        if (ReadBluetoothBattery(snap)) {
            _lastSnapshot = snap;
            _hasLastSnapshot = true;
            return snap;
        }
        _hasLastSnapshot = false;
        return snap;
    }

    snap.receiverPresent = receiverFound;
    snap.isWired = sess.isWired;

    if (sess.isWired) {
        snap.connected = true;
        snap.vendorId = kWiredVid;
        snap.productId = kWiredPid;
        snap.deviceName = "ilovbee B87";
        snap.identity.family = KeyboardFamily::IlovbeeB87;
        snap.identity.finish = KeyboardFinish::BeeForest;

        std::array<uint8_t, kLedConfigLen> cfg{};
        std::array<uint8_t, kPaletteLen> pal{};
        if (WiredReadBlock(sess.handle.Get(), kWiredReadLed, cfg.data(), cfg.size()) &&
            ValidateLedConfig(cfg, false)) {
            _cachedCfg = cfg;
            _hasCachedCfg = true;
            Sleep(30);
            if (WiredReadBlock(sess.handle.Get(), kWiredReadPalette, pal.data(), pal.size())) {
                _cachedPal = pal;
                _hasCachedPal = true;
            }
            DecodeLedConfig(cfg, _hasCachedPal ? std::span<const uint8_t>(_cachedPal) : std::span<const uint8_t>{},
                            snap);
        }
        _lastSnapshot = snap;
        _hasLastSnapshot = true;
        return snap;
    }

    // 2.4G wireless receiver path (3554:FA09)
    snap.vendorId = kWirelessVid;
    snap.productId = kWirelessPid;

    KeyboardIdentity id;
    bool gotIdentityReply = false;
    if (_hasCachedIdentity && !forceRescan) {
        id = _cachedIdentity;
        gotIdentityReply = true;
    } else {
        gotIdentityReply = QueryIdentityLocked(sess.handle.Get(), id);
        if (gotIdentityReply) {
            _cachedIdentity = id;
            _hasCachedIdentity = true;
        } else if (_hasCachedIdentity) {
            id = _cachedIdentity;
        }
    }

    if (id.family == KeyboardFamily::IlovbeeB87) {
        snap.deviceName = "ilovbee B87";
        snap.identity = id;
    } else {
        snap.deviceName = "2.4G 无线键盘";
        snap.identity = id;
    }

    if (!gotIdentityReply) {
        // Receiver is present, but keyboard did not answer 0x05 (asleep or powered off).
        snap.connected = false;
        snap.asleep = true;
        if (snap.identity.family == KeyboardFamily::IlovbeeB87 && _hasLastSnapshot) {
            snap.hasLighting = _lastSnapshot.hasLighting;
            snap.effectId = _lastSnapshot.effectId;
            snap.brightness = _lastSnapshot.brightness;
            snap.speed = _lastSnapshot.speed;
            snap.colorSlot = _lastSnapshot.colorSlot;
            snap.activeColorHex = _lastSnapshot.activeColorHex;
            snap.hasSettings = _lastSnapshot.hasSettings;
            snap.winKeyLocked = _lastSnapshot.winKeyLocked;
            snap.sleepMinutes = _lastSnapshot.sleepMinutes;
            snap.knobLightingMode = _lastSnapshot.knobLightingMode;
            snap.osMode = _lastSnapshot.osMode;
        }
        _lastSnapshot = snap;
        _hasLastSnapshot = true;
        return snap;
    }

    if (id.family != KeyboardFamily::IlovbeeB87) {
        snap.lastError = "未识别的 3554:FA09 键盘型号";
        return snap;
    }

    // On warm polls with cached identity, reading 0x44 directly verifies link
    // liveness and fetches lighting/settings in one round trip.
    if (forceRescan) {
        bool linkOnline = false;
        bool statusAnswered = QueryLinkOnlineLocked(sess.handle.Get(), linkOnline);
        if (!statusAnswered || !linkOnline) {
            snap.connected = false;
            snap.asleep = true;
            _lastSnapshot = snap;
            _hasLastSnapshot = true;
            return snap;
        }
        Sleep(30);
    }

    snap.connected = true;
    snap.asleep = false;

    std::vector<uint8_t> cfgVec;
    if (ReadBlockLocked(sess.handle.Get(), kCmdReadLed, cfgVec, kLedConfigLen, forceRescan ? 3 : 2) &&
        ValidateLedConfig(cfgVec, true)) {
        std::memcpy(_cachedCfg.data(), cfgVec.data(), kLedConfigLen);
        _hasCachedCfg = true;

        // Read palette once per session (or on forceRescan) to keep routine polls fast.
        if (!_hasCachedPal || forceRescan) {
            Sleep(100);
            std::vector<uint8_t> palVec;
            if (ReadBlockLocked(sess.handle.Get(), kCmdReadPalette, palVec, kPaletteLen, forceRescan ? 3 : 2)) {
                std::memcpy(_cachedPal.data(), palVec.data(), kPaletteLen);
                _hasCachedPal = true;
            }
        }
        DecodeLedConfig(_cachedCfg, _hasCachedPal ? std::span<const uint8_t>(_cachedPal) : std::span<const uint8_t>{},
                        snap);
    } else {
        snap.asleep = true;
        snap.connected = false;
        if (_hasLastSnapshot && _lastSnapshot.identity.family == KeyboardFamily::IlovbeeB87) {
            snap.hasLighting = _lastSnapshot.hasLighting;
            snap.effectId = _lastSnapshot.effectId;
            snap.brightness = _lastSnapshot.brightness;
            snap.speed = _lastSnapshot.speed;
            snap.colorSlot = _lastSnapshot.colorSlot;
            snap.activeColorHex = _lastSnapshot.activeColorHex;
            snap.hasSettings = _lastSnapshot.hasSettings;
            snap.winKeyLocked = _lastSnapshot.winKeyLocked;
            snap.sleepMinutes = _lastSnapshot.sleepMinutes;
            snap.knobLightingMode = _lastSnapshot.knobLightingMode;
            snap.osMode = _lastSnapshot.osMode;
        }
    }

    _lastSnapshot = snap;
    _hasLastSnapshot = true;
    return snap;
}

bool ByKeyboardClient::ApplyLighting(bool enabled, const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                                     int brightnessPercent, int speed1to5, std::string& err) {
    ScopedKeyboardMutex guard;
    if (!guard) {
        err = "键盘总线忙";
        return false;
    }
    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) {
        err = "键盘未连接";
        return false;
    }

    if (sess.isWired) {
        std::array<uint8_t, kLedConfigLen> cfg{};
        if (!WiredReadBlock(sess.handle.Get(), kWiredReadLed, cfg.data(), cfg.size()) ||
            !ValidateLedConfig(cfg, false)) {
            err = "读取有线配置失败";
            return false;
        }
        std::array<uint8_t, kPaletteLen> pal{};
        if (_hasCachedPal) {
            pal = _cachedPal;
        } else {
            Sleep(30);
            if (!WiredReadBlock(sess.handle.Get(), kWiredReadPalette, pal.data(), pal.size())) {
                err = "读取有线调色板失败";
                return false;
            }
        }
        const auto origCfg = cfg;
        bool palChanged = false;
        if (!PatchLedAndPalette(cfg, pal, enabled, modeName, r, g, b, brightnessPercent, speed1to5, palChanged)) {
            err = "配置块校验失败";
            return false;
        }
        if (palChanged) {
            if (!WiredWriteBlock(sess.handle.Get(), kWiredWritePalette, pal.data(), pal.size())) {
                err = "写入有线调色板失败";
                return false;
            }
            _cachedPal = pal;
            _hasCachedPal = true;
            Sleep(250);
        }
        if (palChanged || cfg != origCfg) {
            if (!WiredWriteBlock(sess.handle.Get(), kWiredWriteLed, cfg.data(), cfg.size())) {
                err = "写入有线灯效失败";
                return false;
            }
        }
        _cachedCfg = cfg;
        _hasCachedCfg = true;
        return true;
    }

    // 2.4G wireless: verify identity before writing anything.
    if (!_hasCachedIdentity) {
        KeyboardIdentity id;
        if (!QueryIdentityLocked(sess.handle.Get(), id) || id.family != KeyboardFamily::IlovbeeB87) {
            err = "键盘休眠或型号不匹配";
            return false;
        }
        _cachedIdentity = id;
        _hasCachedIdentity = true;
    } else if (_cachedIdentity.family != KeyboardFamily::IlovbeeB87) {
        err = "不支持写入此型号";
        return false;
    }

    // Strictly Read-Modify-Write the live 128-byte wireless config block.
    std::vector<uint8_t> liveCfgVec;
    if (!ReadBlockLocked(sess.handle.Get(), kCmdReadLed, liveCfgVec, kLedConfigLen, 2) ||
        !ValidateLedConfig(liveCfgVec, true)) {
        err = "键盘休眠或读取校验失败";
        return false;
    }
    std::array<uint8_t, kLedConfigLen> cfg{};
    std::memcpy(cfg.data(), liveCfgVec.data(), kLedConfigLen);
    const auto origCfg = cfg;

    std::array<uint8_t, kPaletteLen> pal{};
    if (_hasCachedPal) {
        pal = _cachedPal;
    } else {
        Sleep(100);
        std::vector<uint8_t> livePalVec;
        if (!ReadBlockLocked(sess.handle.Get(), kCmdReadPalette, livePalVec, kPaletteLen, 2)) {
            err = "读取调色板失败";
            return false;
        }
        std::memcpy(pal.data(), livePalVec.data(), kPaletteLen);
        _cachedPal = pal;
        _hasCachedPal = true;
    }

    bool palChanged = false;
    if (!PatchLedAndPalette(cfg, pal, enabled, modeName, r, g, b, brightnessPercent, speed1to5, palChanged)) {
        err = "灯效配置校验失败";
        return false;
    }

    if (palChanged) {
        Sleep(80);
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetPalette, pal, err)) return false;
        _cachedPal = pal;
        _hasCachedPal = true;
        Sleep(180);
    }

    // Avoid redundant non-volatile writes when the keyboard already matches.
    if (palChanged || cfg != origCfg) {
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetLed, cfg, err)) return false;
    }
    _cachedCfg = cfg;
    _hasCachedCfg = true;
    return true;
}

bool ByKeyboardClient::ApplySettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, std::string& err) {
    ScopedKeyboardMutex guard;
    if (!guard) {
        err = "键盘总线忙";
        return false;
    }
    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) {
        err = "键盘未连接";
        return false;
    }

    const uint8_t sleepUnits = static_cast<uint8_t>(std::clamp(sleepMinutes, 0, 20) * 2);

    if (sess.isWired) {
        std::array<uint8_t, kLedConfigLen> cfg{};
        if (!WiredReadBlock(sess.handle.Get(), kWiredReadLed, cfg.data(), cfg.size()) ||
            !ValidateLedConfig(cfg, false)) {
            err = "读取有线配置失败";
            return false;
        }
        cfg[15] = winKeyLocked ? 1u : 0u;
        cfg[24] = sleepUnits;
        cfg[26] = knobLightingMode ? 1u : 0u;
        if (!WiredWriteBlock(sess.handle.Get(), kWiredWriteLed, cfg.data(), cfg.size())) {
            err = "写入键盘设置失败";
            return false;
        }
        _cachedCfg = cfg;
        _hasCachedCfg = true;
        return true;
    }

    if (!_hasCachedIdentity) {
        KeyboardIdentity id;
        if (!QueryIdentityLocked(sess.handle.Get(), id) || id.family != KeyboardFamily::IlovbeeB87) {
            err = "键盘休眠或型号不匹配";
            return false;
        }
        _cachedIdentity = id;
        _hasCachedIdentity = true;
    } else if (_cachedIdentity.family != KeyboardFamily::IlovbeeB87) {
        err = "不支持写入此型号";
        return false;
    }

    std::vector<uint8_t> liveCfgVec;
    if (!ReadBlockLocked(sess.handle.Get(), kCmdReadLed, liveCfgVec, kLedConfigLen, 2) ||
        !ValidateLedConfig(liveCfgVec, true)) {
        err = "键盘休眠或读取校验失败";
        return false;
    }
    std::array<uint8_t, kLedConfigLen> cfg{};
    std::memcpy(cfg.data(), liveCfgVec.data(), kLedConfigLen);
    const auto origCfg = cfg;
    cfg[15] = winKeyLocked ? 1u : 0u;
    cfg[24] = sleepUnits;
    cfg[26] = knobLightingMode ? 1u : 0u;

    if (cfg != origCfg) {
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetLed, cfg, err)) return false;
    }
    _cachedCfg = cfg;
    _hasCachedCfg = true;
    return true;
}

} // namespace checore
