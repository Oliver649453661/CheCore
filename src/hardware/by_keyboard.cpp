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
constexpr uint8_t kWiredReadPsd = 0x82;
constexpr uint8_t kWiredReadLed = 0x84;
constexpr uint8_t kWiredWriteLed = 0x04;
constexpr uint8_t kWiredReadPalette = 0x8A;
constexpr uint8_t kWiredWritePalette = 0x0A;

constexpr size_t kChunkMax = 14;
constexpr size_t kPaletteCount = 23;
constexpr size_t kPaletteColors = 7;
constexpr size_t kPaletteModelOff = 483;
// Single-color effects that read custom RGB from palette slot 0 (1=Static, 2=Pulse,
// 8=Twinkling/Flash, 11=Wave/NeonStream, 12=Reactive, 13=SineWave). Updating all of
// them together makes mode switches single-block 0x04 writes with zero extra flash wear.
constexpr int kSharedColorEffects[] = {1, 2, 8, 11, 12, 13};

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

bool WiredReadBlock(HANDLE h, uint8_t cmd, uint8_t sub, uint8_t* out, size_t len, int maxAttempts = 3) {
    if (len > 512) return false;
    const int attempts = std::clamp(maxAttempts, 1, 5);
    std::array<uint8_t, kWiredFeatureLen> req{};
    req[0] = kWiredReportId;
    req[1] = cmd;
    req[2] = sub;
    req[3] = 0;
    req[4] = 1;
    req[5] = 0;
    req[6] = static_cast<uint8_t>(len & 0xFF);
    req[7] = static_cast<uint8_t>((len >> 8) & 0xFF);
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt > 0) Sleep(60);
        Sleep(15);
        if (!hid::SetFeature(h, req.data(), req.size())) continue;
        Sleep(25);
        std::array<uint8_t, kWiredFeatureLen> rep{};
        rep[0] = kWiredReportId;
        if (!hid::GetFeature(h, rep.data(), rep.size())) continue;
        if (rep[0] != kWiredReportId || rep[1] != cmd) continue;
        std::memcpy(out, rep.data() + 8, len);
        return true;
    }
    return false;
}

bool WiredWriteBlock(HANDLE h, uint8_t cmd, uint8_t sub, const uint8_t* data, size_t len) {
    if (len > 512) return false;
    std::array<uint8_t, kWiredFeatureLen> req{};
    req[0] = kWiredReportId;
    req[1] = cmd;
    req[2] = sub;
    req[3] = 0;
    req[4] = 1;
    req[5] = 0;
    req[6] = static_cast<uint8_t>(len & 0xFF);
    req[7] = static_cast<uint8_t>((len >> 8) & 0xFF);
    std::memcpy(req.data() + 8, data, len);
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt > 0) Sleep(70);
        if (hid::SetFeature(h, req.data(), req.size())) return true;
    }
    return false;
}

bool WiredReadValidatedLed(HANDLE h, std::array<uint8_t, ByKeyboardClient::kLedConfigLen>& out, int maxAttempts = 3) {
    for (int attempt = 0; attempt < std::clamp(maxAttempts, 1, 5); ++attempt) {
        if (attempt > 0) Sleep(70);
        if (WiredReadBlock(h, kWiredReadLed, 0, out.data(), out.size(), 1) &&
            ByKeyboardClient::ValidateLedConfig(out, false)) {
            return true;
        }
    }
    return false;
}

bool WiredReadValidatedPalette(HANDLE h, std::array<uint8_t, ByKeyboardClient::kWiredPaletteLen>& out,
                               int maxAttempts = 3) {
    for (int attempt = 0; attempt < std::clamp(maxAttempts, 1, 5); ++attempt) {
        if (attempt > 0) Sleep(70);
        if (WiredReadBlock(h, kWiredReadPalette, 0, out.data(), out.size(), 1) &&
            ByKeyboardClient::ValidatePalette(out, true)) {
            return true;
        }
    }
    return false;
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

bool MatchesB87Model(std::span<const uint8_t> bytes) {
    if (bytes.size() < ByKeyboardClient::kIlovbeeB87Model.size()) return false;
    for (size_t i = 0; i < ByKeyboardClient::kIlovbeeB87Model.size(); ++i) {
        if (bytes[i] != ByKeyboardClient::kIlovbeeB87Model[i]) return false;
    }
    return true;
}

bool IsMulticolorEffect(int effectId) {
    return effectId == 3 || effectId == 11 || effectId == 15 || effectId == 16 || effectId == 17;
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

    if (MatchesB87Model(id.modelCode)) {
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

KeyboardIdentity ByKeyboardClient::DecodeWiredIdentity(std::span<const uint8_t> psd6,
                                                       std::span<const uint8_t> fwInfo) {
    KeyboardIdentity id;
    if (psd6.size() < 6) return id;
    bool allZero = true;
    for (size_t i = 0; i < 6; ++i) {
        id.modelCode[i] = psd6[i];
        if (psd6[i] != 0) allZero = false;
    }
    if (allZero) return {};
    if (MatchesB87Model(id.modelCode)) {
        id.family = KeyboardFamily::IlovbeeB87;
        id.finish = KeyboardFinish::BeeForest;
    }
    // Wired 0x82 sub=0 returns [00, verByte, 00, 00, ...] (e.g. 0x10 -> "1.0").
    if (fwInfo.size() >= 2 && fwInfo[1] != 0) {
        char fw[16];
        std::snprintf(fw, sizeof(fw), "%u.%u", unsigned(fwInfo[1] >> 4), unsigned(fwInfo[1] & 0x0Fu));
        id.firmwareVersion = fw;
    }
    return id;
}

bool ByKeyboardClient::ValidateLedConfig(std::span<const uint8_t> cfg, bool expectWireless) {
    if (cfg.size() != kLedConfigLen) return false;
    if (cfg[126] != 0x5Au || cfg[127] != 0xA5u) return false;
    // Byte 14 separates wireless (0x01) and wired (0x00) config blocks.
    return cfg[14] == (expectWireless ? 0x01u : 0x00u);
}

bool ByKeyboardClient::ValidatePalette(std::span<const uint8_t> pal, bool expectWired) {
    if (expectWired) {
        if (pal.size() != kWiredPaletteLen) return false;
    } else if (pal.size() != kPaletteLen && pal.size() != kWiredPaletteLen) {
        return false;
    }
    return MatchesB87Model(pal.subspan(kPaletteModelOff, 6));
}

bool ByKeyboardClient::IsEffectSupported(int effectId) {
    if (effectId < 1 || effectId > 20) return false;
    return ((kMaskedEffectBits >> static_cast<unsigned>(effectId - 1)) & 1u) == 0u;
}

int ByKeyboardClient::ParseModeToEffectId(const std::string& modeName) {
    const std::string lo = ToLowerAscii(TrimAscii(modeName));
    if (lo == "off") return 0;
    if (lo == "static") return 1;
    if (lo == "pulse" || lo == "breathing" || lo == "breath") return 2;
    if (lo == "colorcycle" || lo == "cycle" || lo == "spectrum" || lo == "rainbow") return 3;
    if (lo == "wave") return 11;      // 随波逐流 Neon Stream (effect 6 is masked off by firmware!)
    if (lo == "reactive" || lo == "reaction") return 12;
    if (lo == "flash") return 8;      // 繁星点点 Twinkling Stars (always lit, honors motherboard color)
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
    case 15:
    case 16:
        return "ColorCycle";
    case 8:
    case 17:
        return "Flash";
    case 11:
    case 13:
        return "Wave";
    case 12:
        return "Reactive";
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
        pal.size() >= kPaletteLen) {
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

bool ByKeyboardClient::PatchLedAndPalette(std::array<uint8_t, kLedConfigLen>& cfg, std::span<uint8_t> pal,
                                          bool enabled, const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                                          int brightnessPercent, int speed1to5, bool& paletteChanged) {
    paletteChanged = false;
    if (cfg[126] != 0x5Au || cfg[127] != 0xA5u) return false;
    if (pal.size() < kPaletteLen) return false;

    const int reqEff = ParseModeToEffectId(modeName);
    const int hwBri = (enabled && reqEff != 0) ? PercentToHwBrightness(brightnessPercent) : 0;
    const int hwSpd = SpeedToHwSpeed(speed1to5);

    // Turning lights off keeps a valid supported effect slot with brightness = 0
    // so hardware never lands on an unsupported/masked effect ID.
    int targetEff = reqEff;
    if (targetEff == 0) {
        targetEff = IsEffectSupported(static_cast<int>(cfg[10])) ? static_cast<int>(cfg[10]) : 1;
    }
    if (!IsEffectSupported(targetEff)) targetEff = 1;

    cfg[10] = static_cast<uint8_t>(targetEff);

    const bool multicolor = IsMulticolorEffect(targetEff);
    const uint8_t colorSlot = multicolor ? 7u : 0u;
    const size_t slotOff = 56u + static_cast<size_t>(targetEff) * 2u;
    cfg[slotOff] = static_cast<uint8_t>(hwBri);
    cfg[slotOff + 1] = static_cast<uint8_t>(((hwSpd & 0x0Fu) << 4) | (colorSlot & 0x0Fu));

    // Keep slot 0 synchronized across all single-color effects so subsequent mode
    // switches only need a single 128B config write and never rewrite the palette.
    if (!multicolor && hwBri > 0) {
        for (int eff : kSharedColorEffects) {
            if (eff < 0 || eff >= int(kPaletteCount)) continue;
            const size_t palOff = static_cast<size_t>(eff) * kPaletteColors * 3u;
            if (pal[palOff] != r || pal[palOff + 1] != g || pal[palOff + 2] != b) {
                pal[palOff] = r;
                pal[palOff + 1] = g;
                pal[palOff + 2] = b;
                paletteChanged = true;
            }
        }
    }
    return true;
}

void ByKeyboardClient::WaitKeysQuiet(DWORD maxWaitMs) {
    const ULONGLONG deadline = GetTickCount64() + maxWaitMs;
    while (GetTickCount64() < deadline) {
        bool anyKeyDown = false;
        // Check all keyboard virtual keys (skip mouse 0x01..0x07 and toggle lock states).
        for (int vk = 0x08; vk <= 0xFE; ++vk) {
            if (vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL || vk == VK_KANA || vk == VK_JUNJA ||
                vk == VK_FINAL || vk == VK_KANJI || vk == VK_PACKET) {
                continue;
            }
            if ((GetAsyncKeyState(vk) & 0x8000) != 0) {
                anyKeyDown = true;
                break;
            }
        }
        if (!anyKeyDown) return;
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

void ByKeyboardClient::SyncTransportCache(bool isWired) {
    if (_cachedTransportWired != isWired) {
        _cachedTransportWired = isWired;
        _hasCachedCfg = false;
        _hasCachedPal = false;
        _cachedPalLen = 0;
    }
}

void ByKeyboardClient::StoreLastSnapshot(const KeyboardSnapshot& snap) {
    std::lock_guard<std::mutex> lk(_cacheLock);
    _lastSnapshot = snap;
    _hasLastSnapshot = true;
}

bool ByKeyboardClient::LastKnownSnapshot(KeyboardSnapshot& out) const {
    std::lock_guard<std::mutex> lk(_cacheLock);
    if (!_hasLastSnapshot) return false;
    out = _lastSnapshot;
    return true;
}

bool ByKeyboardClient::AcquireWiredSession(bool forceRescan, HidSession& out) {
    // Fast path: reuse verified wired path without SetupAPI enumeration or extra 0x84 probe.
    if (!forceRescan && !_cachedWiredPath.empty() && _hasCachedWiredIdentity) {
        UniqueHandle h = hid::OpenSync(_cachedWiredPath);
        if (h.Valid()) {
            out.handle = std::move(h);
            out.path = _cachedWiredPath;
            out.isWired = true;
            return true;
        }
        _cachedWiredPath.clear();
        _hasCachedWiredIdentity = false;
    }

    auto wiredList = hid::EnumerateByVid(kWiredVid);
    for (const auto& d : wiredList) {
        if (d.productId != kWiredPid || d.featureReportLength != kWiredFeatureLen) continue;
        if (d.usagePage != 0xFF00 || d.usage != 0x01) continue;
        UniqueHandle h = hid::OpenSync(d.path);
        if (!h.Valid()) continue;

        uint8_t psd[6]{};
        if (!WiredReadBlock(h.Get(), kWiredReadPsd, 1, psd, sizeof(psd), 2)) continue;
        uint8_t fwInfo[16]{};
        WiredReadBlock(h.Get(), kWiredReadPsd, 0, fwInfo, sizeof(fwInfo), 1);
        KeyboardIdentity id = DecodeWiredIdentity(psd, fwInfo);
        if (id.family != KeyboardFamily::IlovbeeB87) continue;

        _cachedWiredPath = d.path;
        _cachedWiredIdentity = std::move(id);
        _hasCachedWiredIdentity = true;
        out.handle = std::move(h);
        out.path = d.path;
        out.isWired = true;
        return true;
    }
    _cachedWiredPath.clear();
    _hasCachedWiredIdentity = false;
    return false;
}

bool ByKeyboardClient::AcquireWirelessSession(bool forceRescan, HidSession& out) {
    if (!forceRescan && !_cachedWirelessPath.empty()) {
        UniqueHandle h = hid::OpenOverlapped(_cachedWirelessPath);
        if (h.Valid()) {
            out.handle = std::move(h);
            out.path = _cachedWirelessPath;
            out.isWired = false;
            return true;
        }
        _cachedWirelessPath.clear();
        _hasCachedWirelessIdentity = false;
    }

    auto wirelessList = hid::EnumerateByVidOverlapped(kWirelessVid);
    for (const auto& d : wirelessList) {
        if (d.productId != kWirelessPid) continue;
        if (d.usagePage != 0xFF02 || d.usage != 0x0002) continue;
        if (d.inputReportLength != kPacketLen || d.outputReportLength != kPacketLen) continue;
        UniqueHandle h = hid::OpenOverlapped(d.path);
        if (!h.Valid()) continue;
        _cachedWirelessPath = d.path;
        out.handle = std::move(h);
        out.path = d.path;
        out.isWired = false;
        return true;
    }
    _cachedWirelessPath.clear();
    _hasCachedWirelessIdentity = false;
    return false;
}

bool ByKeyboardClient::AcquireSession(bool forceRescan, HidSession& out, bool& receiverFound) {
    receiverFound = false;
    out = {};
    if (AcquireWiredSession(forceRescan, out)) {
        receiverFound = true;
        return true;
    }
    if (AcquireWirelessSession(forceRescan, out)) {
        receiverFound = true;
        return true;
    }
    return false;
}

bool ByKeyboardClient::QueryIdentityLocked(HANDLE h, KeyboardIdentity& out) {
    WaitKeysQuiet(400);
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
    WaitKeysQuiet(400);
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
    WaitKeysQuiet(500);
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
                if (rx[0] != kReportId || rx[19] != Checksum(std::span<const uint8_t>(rx, 19))) continue;
                if ((rx[1] & 0x7Fu) == writeCmd && rx[3] == static_cast<uint8_t>(idx)) {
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

bool ByKeyboardClient::IsWiredDevicePresent() {
    auto wiredList = hid::EnumerateByVid(kWiredVid);
    for (const auto& d : wiredList) {
        if (d.productId == kWiredPid && d.usagePage == 0xFF00 && d.usage == 0x01 &&
            d.featureReportLength == kWiredFeatureLen) {
            return true;
        }
    }
    return false;
}

KeyboardSnapshot ByKeyboardClient::ReadSnapshot(bool forceRescan, bool respectUserIdle) {
    // Do not send 2.4G radio packets while the user is away: queries reset the
    // keyboard's wireless sleep timer. Preserve the last snapshot verbatim without
    // falsely marking an active keyboard asleep after 25 seconds.
    if (respectUserIdle && !forceRescan && IsUserIdleBeyond(25000)) {
        KeyboardSnapshot cached;
        if (LastKnownSnapshot(cached) && !cached.isWired) return cached;
    }

    KeyboardSnapshot snap;
    ScopedKeyboardMutex guard;
    if (!guard) {
        if (LastKnownSnapshot(snap)) {
            snap.lastError = "键盘总线忙";
            return snap;
        }
        snap.lastError = "键盘总线忙";
        return snap;
    }

    // Routine warm polls must never disrupt active typing or LED PWM:
    // - Wired (258A:0199): Feature reads briefly pause LED scan (visible single blink).
    // - 2.4G wireless (3554:FA09): 0x44 flash bursts share the half-duplex RF link with
    //   keystrokes and can drop key-up packets (causing disconnects / stuck repeating keys).
    // On warm polls of an already-verified keyboard, check OS device presence only (0 USB/RF packets).
    if (!forceRescan) {
        KeyboardSnapshot cached;
        if (LastKnownSnapshot(cached) && cached.connected) {
            if (cached.isWired && !_cachedWiredPath.empty() && _hasCachedWiredIdentity) {
                UniqueHandle h = hid::OpenSync(_cachedWiredPath);
                if (h.Valid()) return cached;
                _cachedWiredPath.clear();
                _hasCachedWiredIdentity = false;
            } else if (!cached.isWired && !cached.isBluetooth && !_cachedWirelessPath.empty() &&
                       _hasCachedWirelessIdentity) {
                if (!IsWiredDevicePresent()) {
                    UniqueHandle h = hid::OpenOverlapped(_cachedWirelessPath);
                    if (h.Valid()) return cached;
                    _cachedWirelessPath.clear();
                    _hasCachedWirelessIdentity = false;
                }
            }
        }
    }

    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(forceRescan, sess, receiverFound)) {
        if (ReadBluetoothBattery(snap)) {
            StoreLastSnapshot(snap);
            return snap;
        }
        {
            std::lock_guard<std::mutex> lk(_cacheLock);
            _hasLastSnapshot = false;
        }
        return snap;
    }

    // If wired open succeeded, confirm live 0x84 before committing to wired transport.
    if (sess.isWired) {
        std::array<uint8_t, kLedConfigLen> cfg{};
        if (WiredReadValidatedLed(sess.handle.Get(), cfg, 3)) {
            SyncTransportCache(true);
            snap.connected = true;
            snap.receiverPresent = true;
            snap.isWired = true;
            snap.vendorId = kWiredVid;
            snap.productId = kWiredPid;
            snap.deviceName = "ilovbee B87";
            snap.identity = _cachedWiredIdentity;

            _cachedCfg = cfg;
            _hasCachedCfg = true;

            // Only read the 512B wired palette on explicit rescan (e.g. --probe / F5);
            // ApplyLighting reads it lazily before color writes to avoid unnecessary MCU reads.
            if (forceRescan) {
                std::array<uint8_t, kWiredPaletteLen> pal{};
                if (WiredReadValidatedPalette(sess.handle.Get(), pal, 3)) {
                    _cachedPal = pal;
                    _cachedPalLen = kWiredPaletteLen;
                    _hasCachedPal = true;
                }
            }
            DecodeLedConfig(_cachedCfg,
                            _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                          : std::span<const uint8_t>{},
                            snap);
            StoreLastSnapshot(snap);
            return snap;
        }

        // Wired interface failed validation (e.g. cable unplugged or switched to 2.4G).
        _cachedWiredPath.clear();
        _hasCachedWiredIdentity = false;
        if (!AcquireWirelessSession(forceRescan, sess)) {
            if (ReadBluetoothBattery(snap)) {
                StoreLastSnapshot(snap);
                return snap;
            }
            return snap;
        }
    }

    // 2.4G wireless receiver path (3554:FA09)
    SyncTransportCache(false);
    snap.receiverPresent = true;
    snap.isWired = false;
    snap.vendorId = kWirelessVid;
    snap.productId = kWirelessPid;

    KeyboardIdentity id;
    bool gotIdentityReply = false;
    if (_hasCachedWirelessIdentity && !forceRescan) {
        id = _cachedWirelessIdentity;
        gotIdentityReply = true;
    } else {
        gotIdentityReply = QueryIdentityLocked(sess.handle.Get(), id);
        if (gotIdentityReply) {
            _cachedWirelessIdentity = id;
            _hasCachedWirelessIdentity = true;
        } else if (_hasCachedWirelessIdentity) {
            id = _cachedWirelessIdentity;
        }
    }

    snap.deviceName = (id.family == KeyboardFamily::IlovbeeB87) ? "ilovbee B87" : "2.4G 无线键盘";
    snap.identity = id;

    auto carryPreviousLightingAndSettings = [&](KeyboardSnapshot& dst) {
        KeyboardSnapshot prev;
        if (LastKnownSnapshot(prev) && prev.identity.family == KeyboardFamily::IlovbeeB87) {
            dst.hasLighting = prev.hasLighting;
            dst.effectId = prev.effectId;
            dst.brightness = prev.brightness;
            dst.speed = prev.speed;
            dst.colorSlot = prev.colorSlot;
            dst.activeColorHex = prev.activeColorHex;
            dst.hasSettings = prev.hasSettings;
            dst.winKeyLocked = prev.winKeyLocked;
            dst.sleepMinutes = prev.sleepMinutes;
            dst.knobLightingMode = prev.knobLightingMode;
            dst.osMode = prev.osMode;
        }
    };

    if (!gotIdentityReply) {
        snap.connected = false;
        snap.asleep = true;
        if (snap.identity.family == KeyboardFamily::IlovbeeB87) carryPreviousLightingAndSettings(snap);
        StoreLastSnapshot(snap);
        return snap;
    }

    if (id.family != KeyboardFamily::IlovbeeB87) {
        snap.lastError = "未识别的 3554:FA09 键盘型号";
        return snap;
    }

    if (forceRescan) {
        bool linkOnline = false;
        bool statusAnswered = QueryLinkOnlineLocked(sess.handle.Get(), linkOnline);
        if (!statusAnswered || !linkOnline) {
            snap.connected = false;
            snap.asleep = true;
            carryPreviousLightingAndSettings(snap);
            StoreLastSnapshot(snap);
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

        // Only read the 35-packet 490B palette on explicit rescan (e.g. --probe / F5);
        // ApplyLighting reads it lazily before color writes to avoid unnecessary RF bursts.
        if (forceRescan) {
            Sleep(100);
            std::vector<uint8_t> palVec;
            if (ReadBlockLocked(sess.handle.Get(), kCmdReadPalette, palVec, kPaletteLen, 3) &&
                ValidatePalette(palVec, false)) {
                std::memcpy(_cachedPal.data(), palVec.data(), kPaletteLen);
                _cachedPalLen = kPaletteLen;
                _hasCachedPal = true;
            }
        }
        DecodeLedConfig(_cachedCfg,
                        _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                      : std::span<const uint8_t>{},
                        snap);
    } else {
        snap.asleep = true;
        snap.connected = false;
        carryPreviousLightingAndSettings(snap);
    }

    StoreLastSnapshot(snap);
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
        SyncTransportCache(true);
        if (!_hasCachedWiredIdentity || _cachedWiredIdentity.family != KeyboardFamily::IlovbeeB87) {
            err = "不支持写入此有线型号";
            return false;
        }

        std::array<uint8_t, kLedConfigLen> cfg{};
        if (!WiredReadValidatedLed(sess.handle.Get(), cfg, 3)) {
            _cachedWiredPath.clear();
            _hasCachedWiredIdentity = false;
            err = "读取有线配置失败";
            return false;
        }

        std::array<uint8_t, kWiredPaletteLen> pal{};
        if (_hasCachedPal && _cachedPalLen == kWiredPaletteLen) {
            pal = _cachedPal;
        } else {
            if (!WiredReadValidatedPalette(sess.handle.Get(), pal, 3)) {
                err = "读取有线调色板失败";
                return false;
            }
            _cachedPal = pal;
            _cachedPalLen = kWiredPaletteLen;
            _hasCachedPal = true;
        }

        const auto origCfg = cfg;
        bool palChanged = false;
        if (!PatchLedAndPalette(cfg, std::span<uint8_t>(pal.data(), kWiredPaletteLen), enabled, modeName, r, g, b,
                                brightnessPercent, speed1to5, palChanged)) {
            err = "配置块校验失败";
            return false;
        }

        if (palChanged) {
            bool palVerified = false;
            for (int attempt = 0; attempt < 2 && !palVerified; ++attempt) {
                Sleep(attempt == 0 ? 120 : 150);
                if (!WiredWriteBlock(sess.handle.Get(), kWiredWritePalette, 0, pal.data(), kWiredPaletteLen)) {
                    err = "写入有线调色板失败";
                    continue;
                }
                Sleep(60);
                std::array<uint8_t, kWiredPaletteLen> verifyPal{};
                if (WiredReadValidatedPalette(sess.handle.Get(), verifyPal, 2)) {
                    bool match = true;
                    for (int eff : kSharedColorEffects) {
                        const size_t off = static_cast<size_t>(eff) * kPaletteColors * 3u;
                        if (verifyPal[off] != pal[off] || verifyPal[off + 1] != pal[off + 1] ||
                            verifyPal[off + 2] != pal[off + 2]) {
                            match = false;
                            break;
                        }
                    }
                    if (match) {
                        pal = verifyPal;
                        palVerified = true;
                    }
                }
            }
            if (!palVerified) {
                if (err.empty()) err = "有线调色板回读校验失败";
                return false;
            }
            _cachedPal = pal;
            _cachedPalLen = kWiredPaletteLen;
            _hasCachedPal = true;
        }

        if (palChanged || cfg != origCfg) {
            const size_t slotOff = 56u + static_cast<size_t>(cfg[10]) * 2u;
            bool cfgVerified = false;
            for (int attempt = 0; attempt < 2 && !cfgVerified; ++attempt) {
                Sleep(60);
                if (!WiredWriteBlock(sess.handle.Get(), kWiredWriteLed, 0, cfg.data(), cfg.size())) {
                    err = "写入有线灯效失败";
                    continue;
                }
                Sleep(60);
                std::array<uint8_t, kLedConfigLen> verifyCfg{};
                if (WiredReadValidatedLed(sess.handle.Get(), verifyCfg, 2) && verifyCfg[10] == cfg[10] &&
                    verifyCfg[slotOff] == cfg[slotOff] && verifyCfg[slotOff + 1] == cfg[slotOff + 1]) {
                    cfg = verifyCfg;
                    cfgVerified = true;
                }
            }
            if (!cfgVerified) {
                if (err.empty()) err = "有线灯效回读校验失败";
                return false;
            }
        }

        _cachedCfg = cfg;
        _hasCachedCfg = true;

        KeyboardSnapshot snap;
        snap.connected = true;
        snap.receiverPresent = true;
        snap.asleep = false;
        snap.isWired = true;
        snap.vendorId = kWiredVid;
        snap.productId = kWiredPid;
        snap.deviceName = "ilovbee B87";
        snap.identity = _cachedWiredIdentity;
        DecodeLedConfig(_cachedCfg, std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen), snap);
        StoreLastSnapshot(snap);
        return true;
    }

    // 2.4G wireless: verify identity before writing anything.
    SyncTransportCache(false);
    if (!_hasCachedWirelessIdentity) {
        KeyboardIdentity id;
        if (!QueryIdentityLocked(sess.handle.Get(), id) || id.family != KeyboardFamily::IlovbeeB87) {
            err = "键盘休眠或型号不匹配";
            return false;
        }
        _cachedWirelessIdentity = id;
        _hasCachedWirelessIdentity = true;
    } else if (_cachedWirelessIdentity.family != KeyboardFamily::IlovbeeB87) {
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

    std::array<uint8_t, kPaletteLen> pal{};
    if (_hasCachedPal && _cachedPalLen == kPaletteLen) {
        std::memcpy(pal.data(), _cachedPal.data(), kPaletteLen);
    } else {
        Sleep(100);
        std::vector<uint8_t> livePalVec;
        if (!ReadBlockLocked(sess.handle.Get(), kCmdReadPalette, livePalVec, kPaletteLen, 2) ||
            !ValidatePalette(livePalVec, false)) {
            err = "读取调色板失败";
            return false;
        }
        std::memcpy(pal.data(), livePalVec.data(), kPaletteLen);
        std::memcpy(_cachedPal.data(), pal.data(), kPaletteLen);
        _cachedPalLen = kPaletteLen;
        _hasCachedPal = true;
    }

    bool palChanged = false;
    if (!PatchLedAndPalette(cfg, std::span<uint8_t>(pal.data(), kPaletteLen), enabled, modeName, r, g, b,
                            brightnessPercent, speed1to5, palChanged)) {
        err = "灯效配置校验失败";
        return false;
    }

    if (palChanged) {
        Sleep(80);
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetPalette, pal, err)) return false;
        std::memcpy(_cachedPal.data(), pal.data(), kPaletteLen);
        _cachedPalLen = kPaletteLen;
        _hasCachedPal = true;
        Sleep(180);
    }

    if (palChanged || cfg != origCfg) {
        if (!palChanged) Sleep(50);
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetLed, cfg, err)) return false;
        Sleep(60);
    }
    _cachedCfg = cfg;
    _hasCachedCfg = true;

    KeyboardSnapshot snap;
    snap.connected = true;
    snap.receiverPresent = true;
    snap.asleep = false;
    snap.isWired = false;
    snap.vendorId = kWirelessVid;
    snap.productId = kWirelessPid;
    snap.deviceName = "ilovbee B87";
    snap.identity = _cachedWirelessIdentity;
    DecodeLedConfig(_cachedCfg, std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen), snap);
    StoreLastSnapshot(snap);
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
        SyncTransportCache(true);
        if (!_hasCachedWiredIdentity || _cachedWiredIdentity.family != KeyboardFamily::IlovbeeB87) {
            err = "不支持写入此有线型号";
            return false;
        }
        std::array<uint8_t, kLedConfigLen> cfg{};
        if (!WiredReadValidatedLed(sess.handle.Get(), cfg, 3)) {
            err = "读取有线配置失败";
            return false;
        }
        const auto origCfg = cfg;
        cfg[15] = winKeyLocked ? 1u : 0u;
        cfg[24] = sleepUnits;
        cfg[26] = knobLightingMode ? 1u : 0u;

        if (cfg != origCfg) {
            bool verified = false;
            for (int attempt = 0; attempt < 2 && !verified; ++attempt) {
                Sleep(60);
                if (!WiredWriteBlock(sess.handle.Get(), kWiredWriteLed, 0, cfg.data(), cfg.size())) {
                    err = "写入键盘设置失败";
                    continue;
                }
                Sleep(60);
                std::array<uint8_t, kLedConfigLen> verifyCfg{};
                if (WiredReadValidatedLed(sess.handle.Get(), verifyCfg, 2) && verifyCfg[15] == cfg[15] &&
                    verifyCfg[24] == cfg[24] && verifyCfg[26] == cfg[26]) {
                    cfg = verifyCfg;
                    verified = true;
                }
            }
            if (!verified) {
                if (err.empty()) err = "键盘设置回读校验失败";
                return false;
            }
        }
        _cachedCfg = cfg;
        _hasCachedCfg = true;

        KeyboardSnapshot snap;
        snap.connected = true;
        snap.receiverPresent = true;
        snap.asleep = false;
        snap.isWired = true;
        snap.vendorId = kWiredVid;
        snap.productId = kWiredPid;
        snap.deviceName = "ilovbee B87";
        snap.identity = _cachedWiredIdentity;
        DecodeLedConfig(_cachedCfg,
                        _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                      : std::span<const uint8_t>{},
                        snap);
        StoreLastSnapshot(snap);
        return true;
    }

    SyncTransportCache(false);
    if (!_hasCachedWirelessIdentity) {
        KeyboardIdentity id;
        if (!QueryIdentityLocked(sess.handle.Get(), id) || id.family != KeyboardFamily::IlovbeeB87) {
            err = "键盘休眠或型号不匹配";
            return false;
        }
        _cachedWirelessIdentity = id;
        _hasCachedWirelessIdentity = true;
    } else if (_cachedWirelessIdentity.family != KeyboardFamily::IlovbeeB87) {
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
        Sleep(50);
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetLed, cfg, err)) return false;
        Sleep(60);
    }
    _cachedCfg = cfg;
    _hasCachedCfg = true;

    KeyboardSnapshot snap;
    snap.connected = true;
    snap.receiverPresent = true;
    snap.asleep = false;
    snap.isWired = false;
    snap.vendorId = kWirelessVid;
    snap.productId = kWirelessPid;
    snap.deviceName = "ilovbee B87";
    snap.identity = _cachedWirelessIdentity;
    DecodeLedConfig(_cachedCfg,
                    _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                  : std::span<const uint8_t>{},
                    snap);
    StoreLastSnapshot(snap);
    return true;
}

} // namespace checore
