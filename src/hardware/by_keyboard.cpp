#include "hardware/by_keyboard.hpp"
#include "core/util.hpp"
#include <setupapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace checore {

namespace {

constexpr wchar_t kKeyboardMutexName[] = L"Local\\CheCore_Keyboard_Hid_Mutex";
constexpr wchar_t kKbCacheShmName[] = L"Local\\CheCore_KbCache_Shm";
constexpr uint32_t kKbCacheMagic = 0x434B4232u; // 'CKB2'
constexpr uint32_t kKbCacheVersion = 1u;
// SH68F90 firmware increments 0x0E25:0x0E26 every 10ms and clears _a_3 = 0 at >200 (2,010ms).
constexpr ULONGLONG kFirmwareRamWatchdogMs = 2350ULL;

#pragma pack(push, 4)
struct SharedKbCache {
    uint32_t magic;
    uint32_t version;
    volatile LONG commitEpoch;
    uint8_t isWired;
    uint8_t hasPal;
    uint16_t palLen;
    uint8_t pal[ByKeyboardClient::kWiredPaletteLen];
    uint8_t hasVisualRgb;
    uint8_t visualRgb[3];
    uint8_t ramActive;
    uint8_t hasWirelessId;
    uint8_t wirelessModel[6];
    char wirelessFw[16];
    uint8_t pad[2];
    ULONGLONG lastRamTxTick;
};
#pragma pack(pop)

struct KbSharedCacheHolder {
    HANDLE mapping = nullptr;
    SharedKbCache* view = nullptr;
    KbSharedCacheHolder() {
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedKbCache),
                                     kKbCacheShmName);
        if (!mapping) return;
        view = static_cast<SharedKbCache*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedKbCache)));
        if (view && (view->magic != kKbCacheMagic || view->version != kKbCacheVersion)) {
            std::memset(view, 0, sizeof(SharedKbCache));
            view->magic = kKbCacheMagic;
            view->version = kKbCacheVersion;
        }
    }
    ~KbSharedCacheHolder() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
    }
};

SharedKbCache* GetKbSharedCache() {
    static KbSharedCacheHolder holder;
    return holder.view;
}

std::atomic<uint32_t> gLocalKbEpoch{1};

bool IsAnyKeyDownNow() {
    for (int vk = 0x08; vk <= 0xFE; ++vk) {
        if (vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL || vk == VK_KANA || vk == VK_JUNJA ||
            vk == VK_FINAL || vk == VK_KANJI || vk == VK_PACKET) {
            continue;
        }
        if ((GetAsyncKeyState(vk) & 0x8000) != 0) return true;
    }
    return false;
}
constexpr uint8_t kCmdSetLed = 0x04;
constexpr uint8_t kCmdIdentity = 0x05;
constexpr uint8_t kCmdStatus = 0x07;
constexpr uint8_t kCmdSetPalette = 0x09;
constexpr uint8_t kCmdReadLed = 0x44;
constexpr uint8_t kCmdReadPalette = 0x49;
constexpr uint8_t kCmdRamLed = 0x88;

constexpr uint8_t kWiredReportId = 0x06;
constexpr size_t kWiredFeatureLen = 520;
constexpr uint8_t kWiredReadPsd = 0x82;
constexpr uint8_t kWiredReadLed = 0x84;
constexpr uint8_t kWiredWriteLed = 0x04;
constexpr uint8_t kWiredRamLed = 0x08;
constexpr uint8_t kWiredReadPalette = 0x8A;
constexpr uint8_t kWiredWritePalette = 0x0A;

constexpr size_t kChunkMax = 14;
constexpr size_t kPaletteCount = 23;
constexpr size_t kPaletteColors = 7;
constexpr size_t kPaletteModelOff = 483;
// Single-color effects sharing hardware palette slots 0..6 (1=Static, 2=Pulse, 7=Ripple,
// 8=Twinkle/Flash, 11=Wave/NeonStream, 12=Reactive, 13=SineWave).
constexpr int kSharedColorEffects[] = {1, 2, 7, 8, 11, 12, 13};
// Slots 0..5 cache CheCore's 6 core swatches so switching them skips 35-packet palette writes.
constexpr std::array<std::array<uint8_t, 3>, 6> kPinnedPaletteRgb = {{
    {0xDC, 0xEE, 0xFF}, // 0: Ice Blue
    {0xFF, 0xFF, 0xFF}, // 1: White
    {0x38, 0xBD, 0xF8}, // 2: Sky Blue
    {0x25, 0x63, 0xEB}, // 3: Cobalt
    {0x22, 0xC5, 0x5E}, // 4: Emerald
    {0xEF, 0x44, 0x44}, // 5: Coral Red
}};
constexpr std::array<uint8_t, 3> kDefaultSlot6Rgb = {0xA8, 0x55, 0xF7}; // 6: Violet (or custom)
// Verified ilovbee B87 physical LED indices for number row '1'..'0' (col 1..10, row 1).
constexpr std::array<uint8_t, 10> kNumberRowLeds = {7, 13, 19, 25, 31, 37, 43, 49, 55, 61};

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

bool WiredReadBlock(HANDLE h, uint8_t cmd, uint8_t sub, uint8_t* out, size_t len, int maxAttempts = 3) {
    if (len > 512) return false;
    const int attempts = std::clamp(maxAttempts, 1, 5);
    std::array<uint8_t, kWiredFeatureLen> req{};
    req[0] = kWiredReportId;
    req[1] = cmd;
    req[2] = sub;
    req[4] = 1;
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
    req[4] = 1;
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

template <typename VerifyFn>
bool WiredWriteAndVerifyLed(HANDLE h, std::array<uint8_t, ByKeyboardClient::kLedConfigLen>& cfg,
                            const char* writeErr, const char* verifyErr, std::string& err, VerifyFn&& matches,
                            ULONGLONG* outWriteTick = nullptr) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        Sleep(attempt == 0 ? 45 : 70);
        if (!WiredWriteBlock(h, kWiredWriteLed, 0, cfg.data(), cfg.size())) {
            err = writeErr;
            continue;
        }
        const ULONGLONG writeTick = GetTickCount64();
        Sleep(45);
        std::array<uint8_t, ByKeyboardClient::kLedConfigLen> verifyCfg{};
        if (WiredReadValidatedLed(h, verifyCfg, 2) && matches(verifyCfg)) {
            cfg = verifyCfg;
            if (outWriteTick) *outWriteTick = writeTick;
            err.clear();
            return true;
        }
    }
    if (err.empty()) err = verifyErr;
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

bool IsKeyTriggeredDarkIdleEffect(int effectId) {
    return effectId == 7 || effectId == 12;
}

void ScaleRgbByHwBrightness(uint8_t r, uint8_t g, uint8_t b, int hwBri, uint8_t& outR, uint8_t& outG, uint8_t& outB) {
    const double scale = std::clamp(hwBri, 0, 4) / 4.0;
    outR = static_cast<uint8_t>(std::lround(r * scale));
    outG = static_cast<uint8_t>(std::lround(g * scale));
    outB = static_cast<uint8_t>(std::lround(b * scale));
}

int FindPinnedSlot(uint8_t r, uint8_t g, uint8_t b) {
    for (int i = 0; i < int(kPinnedPaletteRgb.size()); ++i) {
        if (kPinnedPaletteRgb[i][0] == r && kPinnedPaletteRgb[i][1] == g && kPinnedPaletteRgb[i][2] == b) return i;
    }
    return -1;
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

std::array<uint8_t, ByKeyboardClient::kPacketLen> ByKeyboardClient::BuildRamSolidPacket(uint8_t r, uint8_t g,
                                                                                        uint8_t b) {
    const uint8_t rgb[3] = {r, g, b};
    return BuildPacket(kCmdRamLed, 1, 0, 2, rgb);
}

std::vector<std::array<uint8_t, ByKeyboardClient::kPacketLen>> ByKeyboardClient::BuildRamPerKeyPackets(
    uint8_t r, uint8_t g, uint8_t b, std::span<const uint8_t> ledIndices) {
    std::vector<std::array<uint8_t, kPacketLen>> packets;
    if (ledIndices.empty()) return packets;
    const size_t count = std::min<size_t>(ledIndices.size(), 80);
    std::vector<uint8_t> payload;
    payload.reserve(4 + count);
    payload.push_back(r);
    payload.push_back(g);
    payload.push_back(b);
    payload.push_back(static_cast<uint8_t>(count));
    for (size_t i = 0; i < count; ++i) payload.push_back(ledIndices[i]);
    const size_t nPkg = (payload.size() + kChunkMax - 1) / kChunkMax;
    packets.reserve(nPkg);
    for (size_t idx = 0; idx < nPkg; ++idx) {
        const size_t off = idx * kChunkMax;
        const size_t len = std::min(kChunkMax, payload.size() - off);
        packets.push_back(BuildPacket(kCmdRamLed, static_cast<uint8_t>(nPkg), static_cast<uint8_t>(idx), 1,
                                      std::span<const uint8_t>(payload.data() + off, len)));
    }
    return packets;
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
    if (lo == "ripple" || lo == "ripples") return 7; // Ripples Shining
    if (lo == "twinkle" || lo == "stars" || lo == "flash") return 8; // Twinkling Stars (honors user color)
    if (lo == "wave") return 11; // Neon Stream (effect 6 is masked off by firmware)
    if (lo == "reactive" || lo == "reaction") return 12;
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
    case 7:
        return "Ripple";
    case 8:
    case 17:
        return "Twinkle";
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
    out.debounceLevel = std::clamp<int>(static_cast<int>(cfg[3]) + 1, 1, 8);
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

    // Turning lights off keeps a valid supported effect slot with brightness = 0.
    int targetEff = reqEff;
    if (targetEff == 0) {
        targetEff = IsEffectSupported(static_cast<int>(cfg[10])) ? static_cast<int>(cfg[10]) : 1;
    }
    if (!IsEffectSupported(targetEff)) targetEff = 1;

    cfg[10] = static_cast<uint8_t>(targetEff);

    const bool multicolor = IsMulticolorEffect(targetEff);
    uint8_t colorSlot = multicolor ? 7u : 0u;
    const size_t slotOff = 56u + static_cast<size_t>(targetEff) * 2u;

    if (!multicolor && hwBri > 0) {
        // Reuse any existing hardware slot (0..6) already synced across shared effects to skip Flash palette writes.
        int hitSlot = -1;
        for (int s = 0; s < int(kPaletteColors); ++s) {
            bool allMatch = true;
            for (int eff : kSharedColorEffects) {
                const size_t off = static_cast<size_t>(eff) * kPaletteColors * 3u + static_cast<size_t>(s) * 3u;
                if (pal[off] != r || pal[off + 1] != g || pal[off + 2] != b) {
                    allMatch = false;
                    break;
                }
            }
            if (allMatch) {
                hitSlot = s;
                break;
            }
        }

        if (hitSlot >= 0) {
            colorSlot = static_cast<uint8_t>(hitSlot);
        } else {
            const int pinned = FindPinnedSlot(r, g, b);
            const int targetSlot = (pinned >= 0) ? pinned : 6;
            colorSlot = static_cast<uint8_t>(targetSlot);

            // While paying for a palette write, seed pinned slots 0..5 (and default slot 6 if unseeded)
            // so future preset switches stay 0x04-only. Bytes 483..511 are never touched.
            for (int eff : kSharedColorEffects) {
                if (eff < 0 || eff >= int(kPaletteCount)) continue;
                const size_t rowBase = static_cast<size_t>(eff) * kPaletteColors * 3u;
                for (int s = 0; s < int(kPinnedPaletteRgb.size()); ++s) {
                    const size_t off = rowBase + static_cast<size_t>(s) * 3u;
                    const auto& prgb = kPinnedPaletteRgb[s];
                    if (pal[off] != prgb[0] || pal[off + 1] != prgb[1] || pal[off + 2] != prgb[2]) {
                        pal[off] = prgb[0];
                        pal[off + 1] = prgb[1];
                        pal[off + 2] = prgb[2];
                        paletteChanged = true;
                    }
                }
                const size_t off6 = rowBase + 6u * 3u;
                if (targetSlot == 6) {
                    if (pal[off6] != r || pal[off6 + 1] != g || pal[off6 + 2] != b) {
                        pal[off6] = r;
                        pal[off6 + 1] = g;
                        pal[off6 + 2] = b;
                        paletteChanged = true;
                    }
                } else {
                    const bool factoryWhiteOrZero =
                        (pal[off6] == 0xFF && pal[off6 + 1] == 0xFF && pal[off6 + 2] == 0xFF) ||
                        (pal[off6] == 0x00 && pal[off6 + 1] == 0x00 && pal[off6 + 2] == 0x00);
                    if (factoryWhiteOrZero) {
                        pal[off6] = kDefaultSlot6Rgb[0];
                        pal[off6 + 1] = kDefaultSlot6Rgb[1];
                        pal[off6 + 2] = kDefaultSlot6Rgb[2];
                        paletteChanged = true;
                    }
                }
            }
        }
    } else if (!multicolor && hwBri == 0) {
        colorSlot = cfg[slotOff + 1] & 0x0Fu;
        if (colorSlot >= kPaletteColors) colorSlot = 0;
    }

    cfg[slotOff] = static_cast<uint8_t>(hwBri);
    cfg[slotOff + 1] = static_cast<uint8_t>(((hwSpd & 0x0Fu) << 4) | (colorSlot & 0x0Fu));
    return true;
}

void ByKeyboardClient::WaitKeysQuiet(DWORD maxWaitMs) {
    const ULONGLONG deadline = GetTickCount64() + maxWaitMs;
    while (GetTickCount64() < deadline) {
        if (!IsAnyKeyDownNow()) return;
        Sleep(15);
    }
}

bool ByKeyboardClient::IsUserIdleBeyond(DWORD thresholdMs) {
    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (!GetLastInputInfo(&lii)) return false;
    return (GetTickCount() - lii.dwTime) >= thresholdMs;
}

void ByKeyboardClient::SyncTransportCache(bool isWired) {
    if (_cachedTransportWired != isWired) {
        _cachedTransportWired = isWired;
        _hasCachedPal = false;
        _cachedPalLen = 0;
    }
}

void ByKeyboardClient::LoadSharedCacheLocked(bool isWired) {
    auto* c = GetKbSharedCache();
    if (!c || c->magic != kKbCacheMagic || c->version != kKbCacheVersion) return;
    if (c->hasPal && (c->isWired != 0) == isWired) {
        const size_t expected = isWired ? kWiredPaletteLen : kPaletteLen;
        if (c->palLen == expected && ValidatePalette(std::span<const uint8_t>(c->pal, expected), isWired)) {
            std::memcpy(_cachedPal.data(), c->pal, expected);
            _cachedPalLen = expected;
            _hasCachedPal = true;
            _cachedTransportWired = isWired;
        }
    }
    if (!isWired && c->hasWirelessId && !_hasCachedWirelessIdentity) {
        KeyboardIdentity id;
        std::memcpy(id.modelCode, c->wirelessModel, 6);
        if (MatchesB87Model(id.modelCode)) {
            id.family = KeyboardFamily::IlovbeeB87;
            id.finish = KeyboardFinish::BeeForest;
            id.firmwareVersion = std::string(c->wirelessFw, strnlen(c->wirelessFw, sizeof(c->wirelessFw)));
            _cachedWirelessIdentity = std::move(id);
            _hasCachedWirelessIdentity = true;
        }
    }
    if (c->hasVisualRgb) {
        _ramRgb = {c->visualRgb[0], c->visualRgb[1], c->visualRgb[2]};
        _hasVisualRgb = true;
    }
    if (c->lastRamTxTick > _lastRamTxTick) _lastRamTxTick = c->lastRamTxTick;
    const ULONGLONG now = GetTickCount64();
    const bool ramFresh = (_lastRamTxTick > 0 && now >= _lastRamTxTick &&
                           (now - _lastRamTxTick) < kFirmwareRamWatchdogMs);
    _ramActive = (c->ramActive != 0) && ramFresh;
}

void ByKeyboardClient::SaveSharedCacheLocked(bool isWired) {
    auto* c = GetKbSharedCache();
    if (!c || c->magic != kKbCacheMagic || c->version != kKbCacheVersion) return;
    if (_hasCachedPal && _cachedPalLen <= kWiredPaletteLen) {
        c->isWired = isWired ? 1u : 0u;
        c->palLen = static_cast<uint16_t>(_cachedPalLen);
        std::memcpy(c->pal, _cachedPal.data(), _cachedPalLen);
        c->hasPal = 1u;
    }
    if (!isWired && _hasCachedWirelessIdentity && _cachedWirelessIdentity.family == KeyboardFamily::IlovbeeB87) {
        std::memcpy(c->wirelessModel, _cachedWirelessIdentity.modelCode, 6);
        std::memset(c->wirelessFw, 0, sizeof(c->wirelessFw));
        const size_t n = std::min(_cachedWirelessIdentity.firmwareVersion.size(), sizeof(c->wirelessFw) - 1);
        if (n > 0) std::memcpy(c->wirelessFw, _cachedWirelessIdentity.firmwareVersion.data(), n);
        c->hasWirelessId = 1u;
    }
    if (_hasVisualRgb) {
        c->visualRgb[0] = _ramRgb[0];
        c->visualRgb[1] = _ramRgb[1];
        c->visualRgb[2] = _ramRgb[2];
        c->hasVisualRgb = 1u;
    }
    c->ramActive = _ramActive ? 1u : 0u;
    if (_lastRamTxTick > c->lastRamTxTick) c->lastRamTxTick = _lastRamTxTick;
}

uint32_t ByKeyboardClient::BumpSharedEpoch() {
    if (auto* c = GetKbSharedCache(); c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion) {
        return static_cast<uint32_t>(InterlockedIncrement(&c->commitEpoch));
    }
    return gLocalKbEpoch.fetch_add(1, std::memory_order_relaxed) + 1u;
}

bool ByKeyboardClient::IsEpochCancelled(uint32_t myEpoch, CancelToken cancel) const {
    if (cancel.Cancelled()) return true;
    if (myEpoch == 0) return false;
    if (auto* c = GetKbSharedCache(); c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion) {
        return static_cast<uint32_t>(InterlockedCompareExchange(&c->commitEpoch, 0, 0)) != myEpoch;
    }
    return gLocalKbEpoch.load(std::memory_order_relaxed) != myEpoch;
}

bool ByKeyboardClient::IsFirmwareRamModeWarmLocked() const {
    if (_ramActive) return true;
    if (_lastRamTxTick == 0) return false;
    const ULONGLONG now = GetTickCount64();
    return now >= _lastRamTxTick && (now - _lastRamTxTick) < kFirmwareRamWatchdogMs;
}

ByKeyboardClient::UnlockWindow ByKeyboardClient::ComputeUnlockWindow(bool isWired, bool wasRamActive) {
    if (wasRamActive) return {2860, 3080}; // 3,000ms MCU lockout when _a_3 == 1 (wired & 2.4G)
    if (isWired) return {120, 240};        // 200ms MCU lockout when _a_3 == 0 (wired)
    return {510, 660};                     // 600ms MCU lockout when _a_3 == 0 (2.4G)
}

void ByKeyboardClient::SeedFromSnapshot(const KeyboardSnapshot& snap, const std::string& fallbackHex,
                                        int fallbackBrightness, const std::string& fallbackMode) {
    {
        std::lock_guard<std::mutex> lk(_cacheLock);
        if (!_hasLastSnapshot) {
            _lastSnapshot = snap;
            _hasLastSnapshot = true;
        }
    }
    if (_hasVisualRgb) return;
    if (snap.connected && !snap.isBluetooth && snap.hasLighting) {
        if (snap.brightness > 0 && snap.effectId != 0 && !IsKeyTriggeredDarkIdleEffect(snap.effectId)) {
            uint8_t pr = 0x38, pg = 0xBD, pb = 0xF8;
            if (!IsMulticolorEffect(snap.effectId) && !snap.activeColorHex.empty()) {
                AppConfig::ParseHexRgb(snap.activeColorHex, pr, pg, pb);
            }
            uint8_t sr = 0, sg = 0, sb = 0;
            ScaleRgbByHwBrightness(pr, pg, pb, snap.brightness, sr, sg, sb);
            _ramRgb = {sr, sg, sb};
            _hasVisualRgb = true;
            return;
        }
        _ramRgb = {0, 0, 0};
        _hasVisualRgb = true;
        return;
    }
    if (!fallbackHex.empty() && fallbackBrightness > 0) {
        const int eff = fallbackMode.empty() ? 1 : ParseModeToEffectId(fallbackMode);
        if (eff != 0 && !IsKeyTriggeredDarkIdleEffect(eff)) {
            uint8_t pr = 0x38, pg = 0xBD, pb = 0xF8;
            if (!IsMulticolorEffect(eff)) AppConfig::ParseHexRgb(fallbackHex, pr, pg, pb);
            uint8_t sr = 0, sg = 0, sb = 0;
            ScaleRgbByHwBrightness(pr, pg, pb, PercentToHwBrightness(fallbackBrightness), sr, sg, sb);
            _ramRgb = {sr, sg, sb};
            _hasVisualRgb = true;
        }
    }
}

void ByKeyboardClient::StoreLastSnapshot(const KeyboardSnapshot& snap) {
    std::lock_guard<std::mutex> lk(_cacheLock);
    _lastSnapshot = snap;
    _hasLastSnapshot = true;
}

KeyboardSnapshot ByKeyboardClient::BuildAndStoreSnapshot(bool isWired, std::span<const uint8_t> cfg) {
    KeyboardSnapshot snap;
    snap.connected = true;
    snap.receiverPresent = true;
    snap.asleep = false;
    snap.isWired = isWired;
    snap.vendorId = isWired ? kWiredVid : kWirelessVid;
    snap.productId = isWired ? kWiredPid : kWirelessPid;
    snap.deviceName = "ilovbee B87";
    snap.identity = isWired ? _cachedWiredIdentity : _cachedWirelessIdentity;
    DecodeLedConfig(cfg,
                    _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                  : std::span<const uint8_t>{},
                    snap);
    StoreLastSnapshot(snap);
    return snap;
}

bool ByKeyboardClient::LastKnownSnapshot(KeyboardSnapshot& out) const {
    std::lock_guard<std::mutex> lk(_cacheLock);
    if (!_hasLastSnapshot) return false;
    out = _lastSnapshot;
    return true;
}

bool ByKeyboardClient::AcquireWiredSession(bool forceRescan, HidSession& out) {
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

    auto wiredList = hid::EnumerateByVid(kWiredVid, kWiredPid);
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

    auto wirelessList = hid::EnumerateByVidOverlapped(kWirelessVid, kWirelessPid);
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
    if (AcquireWiredSession(forceRescan, out) || AcquireWirelessSession(forceRescan, out)) {
        receiverFound = true;
        return true;
    }
    return false;
}

bool ByKeyboardClient::EnsureWirelessB87Locked(HANDLE h, std::string& err) {
    if (!_hasCachedWirelessIdentity) {
        KeyboardIdentity id;
        if (!QueryIdentityLocked(h, id) || id.family != KeyboardFamily::IlovbeeB87) {
            err = "键盘休眠或型号不匹配";
            return false;
        }
        _cachedWirelessIdentity = std::move(id);
        _hasCachedWirelessIdentity = true;
    } else if (_cachedWirelessIdentity.family != KeyboardFamily::IlovbeeB87) {
        err = "不支持写入此型号";
        return false;
    }
    return true;
}

bool ByKeyboardClient::QueryIdentityLocked(HANDLE h, KeyboardIdentity& out) {
    WaitKeysQuiet(400);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) Sleep(40);
        hid::FlushQueue(h);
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
    hid::FlushQueue(h);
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
        hid::FlushQueue(h);
        auto req = BuildPacket(readCmd, 1, 0, 0, {});
        if (!hid::WriteReport(h, req.data(), req.size(), 350)) continue;

        std::array<std::array<uint8_t, kChunkMax>, 64> chunks{};
        std::array<uint8_t, 64> chunkLens{};
        uint64_t receivedMask = 0;
        int total = -1;
        auto fullMaskFor = [](int n) -> uint64_t {
            return (n >= 64) ? ~0ull : ((1ull << static_cast<unsigned>(n)) - 1ull);
        };
        uint8_t rx[kPacketLen]{};
        for (int tries = 0; tries < 96; ++tries) {
            if (!hid::ReadReport(h, rx, sizeof(rx), tries == 0 ? 450 : 180)) break;
            if (rx[0] != kReportId || rx[1] != readCmd) continue;
            if (rx[19] != Checksum(std::span<const uint8_t>(rx, 19))) continue;
            if (rx[2] & 0x80u) break;
            const int pktTotal = static_cast<int>(rx[2] & 0x7Fu);
            const int idx = static_cast<int>(rx[3]);
            const int dlen = static_cast<int>(rx[4] & 0x0Fu);
            if (pktTotal <= 0 || pktTotal > 64 || idx >= pktTotal || dlen > int(kChunkMax)) continue;
            total = pktTotal;
            std::memcpy(chunks[idx].data(), rx + 5, static_cast<size_t>(dlen));
            chunkLens[idx] = static_cast<uint8_t>(dlen);
            receivedMask |= (1ull << static_cast<unsigned>(idx));
            const uint64_t need = fullMaskFor(total);
            if ((receivedMask & need) == need) break;
        }
        if (total > 0 && (receivedMask & fullMaskFor(total)) == fullMaskFor(total)) {
            out.reserve(expectedLen);
            for (int i = 0; i < total; ++i) {
                out.insert(out.end(), chunks[i].data(), chunks[i].data() + chunkLens[i]);
            }
            if (out.size() == expectedLen) return true;
            out.clear();
        }
    }
    return false;
}

bool ByKeyboardClient::WriteBlockLocked(HANDLE h, uint8_t writeCmd, std::span<const uint8_t> payload,
                                        std::string& err) {
    WaitKeysQuiet(500);
    hid::FlushQueue(h);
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
        if (idx + 1 < nPkg) Sleep(3);
    }
    return true;
}

bool ByKeyboardClient::ReadBluetoothBattery(KeyboardSnapshot& out) {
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
    auto wiredList = hid::EnumerateByVid(kWiredVid, kWiredPid);
    for (const auto& d : wiredList) {
        if (d.productId == kWiredPid && d.usagePage == 0xFF00 && d.usage == 0x01 &&
            d.featureReportLength == kWiredFeatureLen) {
            return true;
        }
    }
    return false;
}

KeyboardSnapshot ByKeyboardClient::ReadSnapshot(bool forceRescan, bool respectUserIdle) {
    // Skip 2.4G packets while user is idle so wireless sleep timer is not reset.
    if (respectUserIdle && !forceRescan && IsUserIdleBeyond(25000)) {
        KeyboardSnapshot cached;
        if (LastKnownSnapshot(cached) && !cached.isWired) return cached;
    }

    KeyboardSnapshot snap;
    ScopedKeyboardMutex guard;
    if (!guard) {
        LastKnownSnapshot(snap);
        snap.lastError = "键盘总线忙";
        return snap;
    }

    // Warm polls on an already-verified keyboard check OS handle presence only:
    // avoids wired Feature LED blinks and 2.4G half-duplex RF keystroke collisions.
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

    if (sess.isWired) {
        std::array<uint8_t, kLedConfigLen> cfg{};
        if (WiredReadValidatedLed(sess.handle.Get(), cfg, 3)) {
            SyncTransportCache(true);
            LoadSharedCacheLocked(true);
            if (forceRescan || !_hasCachedPal) {
                std::array<uint8_t, kWiredPaletteLen> pal{};
                if (WiredReadValidatedPalette(sess.handle.Get(), pal, 3)) {
                    _cachedPal = pal;
                    _cachedPalLen = kWiredPaletteLen;
                    _hasCachedPal = true;
                }
            }
            if (!_ramActive) {
                uint8_t vr = 0, vg = 0, vb = 0;
                ResolveStartRgb(vr, vg, vb, cfg,
                                _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                              : std::span<const uint8_t>{});
                _ramRgb = {vr, vg, vb};
                _hasVisualRgb = true;
            }
            SaveSharedCacheLocked(true);
            return BuildAndStoreSnapshot(true, cfg);
        }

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
    LoadSharedCacheLocked(false);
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
            dst.debounceLevel = prev.debounceLevel;
        }
    };

    auto tryBluetoothFallback = [&]() -> bool {
        KeyboardSnapshot btSnap;
        if (!ReadBluetoothBattery(btSnap)) return false;
        snap = std::move(btSnap);
        StoreLastSnapshot(snap);
        return true;
    };

    if (!gotIdentityReply) {
        if (tryBluetoothFallback()) return snap;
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
        if (!QueryLinkOnlineLocked(sess.handle.Get(), linkOnline) || !linkOnline) {
            if (tryBluetoothFallback()) return snap;
            snap.connected = false;
            snap.asleep = true;
            carryPreviousLightingAndSettings(snap);
            StoreLastSnapshot(snap);
            return snap;
        }
        Sleep(30);
    }

    std::vector<uint8_t> cfgVec;
    if (ReadBlockLocked(sess.handle.Get(), kCmdReadLed, cfgVec, kLedConfigLen, forceRescan ? 3 : 2) &&
        ValidateLedConfig(cfgVec, true)) {
        if (forceRescan || !_hasCachedPal) {
            Sleep(80);
            std::vector<uint8_t> palVec;
            if (ReadBlockLocked(sess.handle.Get(), kCmdReadPalette, palVec, kPaletteLen, 3) &&
                ValidatePalette(palVec, false)) {
                std::memcpy(_cachedPal.data(), palVec.data(), kPaletteLen);
                _cachedPalLen = kPaletteLen;
                _hasCachedPal = true;
            }
        }
        if (!_ramActive) {
            uint8_t vr = 0, vg = 0, vb = 0;
            ResolveStartRgb(vr, vg, vb, cfgVec,
                            _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                          : std::span<const uint8_t>{});
            _ramRgb = {vr, vg, vb};
            _hasVisualRgb = true;
        }
        SaveSharedCacheLocked(false);
        return BuildAndStoreSnapshot(false, cfgVec);
    }

    if (tryBluetoothFallback()) return snap;
    snap.asleep = true;
    snap.connected = false;
    carryPreviousLightingAndSettings(snap);
    StoreLastSnapshot(snap);
    return snap;
}

bool ByKeyboardClient::SendSolidRamLocked(HANDLE h, bool isWired, uint8_t r, uint8_t g, uint8_t b) {
    bool ok = false;
    if (isWired) {
        std::array<uint8_t, kWiredFeatureLen> req{};
        req[0] = kWiredReportId;
        req[1] = kWiredRamLed;
        req[2] = 0x02; // index 2: solid fill all 126 LEDs in volatile RAM
        req[4] = 1;
        req[6] = 3;
        req[8] = r;
        req[9] = g;
        req[10] = b;
        ok = hid::SetFeature(h, req.data(), req.size());
    } else {
        auto pkt = BuildRamSolidPacket(r, g, b);
        ok = hid::WriteReport(h, pkt.data(), pkt.size(), 150);
    }
    if (ok) {
        _lastRamTxTick = GetTickCount64();
        if (auto* c = GetKbSharedCache(); c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion) {
            c->lastRamTxTick = _lastRamTxTick;
        }
    }
    return ok;
}

bool ByKeyboardClient::SendPerKeyRamLocked(HANDLE h, bool isWired, uint8_t r, uint8_t g, uint8_t b,
                                           std::span<const uint8_t> ledIndices) {
    bool ok = false;
    if (isWired) {
        std::array<uint8_t, kWiredFeatureLen> req{};
        req[0] = kWiredReportId;
        req[1] = kWiredRamLed;
        req[2] = 0x00; // index 0: 378B interleaved [R,G,B] x 126 LEDs in volatile RAM
        req[4] = 1;
        req[6] = static_cast<uint8_t>(378 & 0xFF);
        req[7] = static_cast<uint8_t>((378 >> 8) & 0xFF);
        for (uint8_t idx : ledIndices) {
            if (idx >= 126) continue;
            const size_t off = 8u + static_cast<size_t>(idx) * 3u;
            req[off] = r;
            req[off + 1] = g;
            req[off + 2] = b;
        }
        ok = hid::SetFeature(h, req.data(), req.size());
    } else {
        auto packets = BuildRamPerKeyPackets(r, g, b, ledIndices);
        ok = true;
        for (size_t i = 0; i < packets.size(); ++i) {
            if (!hid::WriteReport(h, packets[i].data(), packets[i].size(), 150)) {
                ok = false;
                break;
            }
            if (i + 1 < packets.size()) Sleep(14);
        }
    }
    if (ok) {
        _lastRamTxTick = GetTickCount64();
        if (auto* c = GetKbSharedCache(); c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion) {
            c->lastRamTxTick = _lastRamTxTick;
        }
    }
    return ok;
}

bool ByKeyboardClient::FadeSolidRamLocked(HANDLE h, bool isWired, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t er,
                                          uint8_t eg, uint8_t eb, int steps, int stepMs, CancelToken cancel,
                                          uint32_t myEpoch) {
    if (steps <= 1) {
        if (IsEpochCancelled(myEpoch, cancel)) return false;
        if (_ramActive && _ramRgb[0] == er && _ramRgb[1] == eg && _ramRgb[2] == eb) return true;
        if (!SendSolidRamLocked(h, isWired, er, eg, eb)) return false;
        _ramRgb = {er, eg, eb};
        _hasVisualRgb = true;
        _ramActive = true;
        return true;
    }
    const ULONGLONG tStart = GetTickCount64();
    for (int i = 1; i <= steps; ++i) {
        if (IsEpochCancelled(myEpoch, cancel)) return false;
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const double e = t * t * (3.0 - 2.0 * t);
        const uint8_t r = static_cast<uint8_t>(std::lround(sr + (static_cast<double>(er) - sr) * e));
        const uint8_t g = static_cast<uint8_t>(std::lround(sg + (static_cast<double>(eg) - sg) * e));
        const uint8_t b = static_cast<uint8_t>(std::lround(sb + (static_cast<double>(eb) - sb) * e));
        if (!_ramActive || _ramRgb[0] != r || _ramRgb[1] != g || _ramRgb[2] != b) {
            if (!SendSolidRamLocked(h, isWired, r, g, b)) return false;
            _ramRgb = {r, g, b};
            _hasVisualRgb = true;
            _ramActive = true;
        }
        if (i < steps && stepMs > 0) {
            const ULONGLONG target = tStart + static_cast<ULONGLONG>(i) * static_cast<ULONGLONG>(stepMs);
            while (true) {
                const ULONGLONG now = GetTickCount64();
                if (now >= target) break;
                if (IsEpochCancelled(myEpoch, cancel)) return false;
                Sleep(static_cast<DWORD>(std::min<ULONGLONG>(16ULL, target - now)));
            }
        }
    }
    return true;
}

bool ByKeyboardClient::CatchUnlockAndFadeInLocked(HANDLE h, bool isWired, ULONGLONG tWriteDone, bool wasRamActive,
                                                  uint8_t tr, uint8_t tg, uint8_t tb, CancelToken cancel,
                                                  uint32_t myEpoch) {
    if (!tr && !tg && !tb) return true;
    const UnlockWindow win = ComputeUnlockWindow(isWired, wasRamActive);
    const ULONGLONG holdStart = tWriteDone + win.holdStartMs;
    const ULONGLONG holdEnd = tWriteDone + win.holdEndMs;

    // Phase 1: quiet wait during MCU _7_2 == 1 lockout (preemptible in <=20ms across processes).
    while (true) {
        if (IsEpochCancelled(myEpoch, cancel)) return false;
        const ULONGLONG now = GetTickCount64();
        if (now >= holdStart) break;
        Sleep(static_cast<DWORD>(std::min<ULONGLONG>(20ULL, holdStart - now)));
    }

    // Phase 2: latch RAM (0,0,0) right as _7_2 clears 1->0 (faster than 21ms MCU LED frame tick)
    // so Flash lighting never snaps on at 100% before our visible fade-in begins.
    ULONGLONG nextPing = GetTickCount64();
    while (true) {
        if (IsEpochCancelled(myEpoch, cancel)) return false;
        const ULONGLONG now = GetTickCount64();
        if (now >= holdEnd) break;
        if (isWired || !IsAnyKeyDownNow()) {
            SendSolidRamLocked(h, isWired, 0, 0, 0);
            _ramRgb = {0, 0, 0};
            _hasVisualRgb = true;
            _ramActive = true;
        }
        nextPing += 8ULL;
        const ULONGLONG after = GetTickCount64();
        if (after < nextPing) {
            const ULONGLONG cap = std::min(nextPing, holdEnd);
            if (after < cap) Sleep(static_cast<DWORD>(cap - after));
        } else {
            nextPing = after;
        }
    }

    // Phase 3: smooth 280ms visible fade-in while _7_2 == 0 and _a_3 == 1.
    return FadeSolidRamLocked(h, isWired, 0, 0, 0, tr, tg, tb, 14, 20, cancel, myEpoch);
}

void ByKeyboardClient::ResolveStartRgb(uint8_t& r, uint8_t& g, uint8_t& b, std::span<const uint8_t> liveCfg,
                                       std::span<const uint8_t> livePal) const {
    if (_ramActive) {
        r = _ramRgb[0];
        g = _ramRgb[1];
        b = _ramRgb[2];
        return;
    }
    if (liveCfg.size() == kLedConfigLen && liveCfg[126] == 0x5Au && liveCfg[127] == 0xA5u) {
        const int eff = static_cast<int>(liveCfg[10]);
        if (eff >= 1 && eff <= 20 && !IsKeyTriggeredDarkIdleEffect(eff)) {
            const size_t slotOff = 56u + static_cast<size_t>(eff) * 2u;
            const int bri = std::clamp<int>(liveCfg[slotOff], 0, 4);
            const int slot = static_cast<int>(liveCfg[slotOff + 1] & 0x0Fu);
            if (bri > 0) {
                uint8_t pr = 0x38, pg = 0xBD, pb = 0xF8;
                if (!IsMulticolorEffect(eff) && slot >= 0 && slot < int(kPaletteColors) &&
                    livePal.size() >= kPaletteLen) {
                    const size_t off = static_cast<size_t>(eff) * kPaletteColors * 3u + static_cast<size_t>(slot) * 3u;
                    pr = livePal[off];
                    pg = livePal[off + 1];
                    pb = livePal[off + 2];
                }
                ScaleRgbByHwBrightness(pr, pg, pb, bri, r, g, b);
                return;
            }
        }
    }
    if (_hasVisualRgb) {
        r = _ramRgb[0];
        g = _ramRgb[1];
        b = _ramRgb[2];
        return;
    }
    KeyboardSnapshot prev;
    if (LastKnownSnapshot(prev) && prev.connected && !prev.isBluetooth && prev.hasLighting && prev.brightness > 0 &&
        prev.effectId != 0 && !IsKeyTriggeredDarkIdleEffect(prev.effectId)) {
        uint8_t pr = 0x38, pg = 0xBD, pb = 0xF8;
        if (!IsMulticolorEffect(prev.effectId) && !prev.activeColorHex.empty()) {
            AppConfig::ParseHexRgb(prev.activeColorHex, pr, pg, pb);
        }
        ScaleRgbByHwBrightness(pr, pg, pb, prev.brightness, r, g, b);
        return;
    }
    r = g = b = 0;
}

bool ByKeyboardClient::KeepAliveRam() {
    ScopedKeyboardMutex guard(120);
    if (!guard) return false;
    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) return false;

    SyncTransportCache(sess.isWired);
    LoadSharedCacheLocked(sess.isWired);
    if (!_ramActive || !_hasVisualRgb) return true;
    if (!sess.isWired && IsAnyKeyDownNow()) return true;

    const bool ok = SendSolidRamLocked(sess.handle.Get(), sess.isWired, _ramRgb[0], _ramRgb[1], _ramRgb[2]);
    if (ok) SaveSharedCacheLocked(sess.isWired);
    return ok;
}

bool ByKeyboardClient::PreviewLighting(bool enabled, uint8_t r, uint8_t g, uint8_t b, int brightnessPercent,
                                       CancelToken cancel) {
    if (cancel.Cancelled()) return false;
    const uint32_t myEpoch = BumpSharedEpoch();
    ScopedKeyboardMutex guard(800);
    if (!guard || IsEpochCancelled(myEpoch, cancel)) return false;
    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) return false;

    if (sess.isWired) {
        SyncTransportCache(true);
        LoadSharedCacheLocked(true);
        if (!_hasCachedWiredIdentity || _cachedWiredIdentity.family != KeyboardFamily::IlovbeeB87) return false;
    } else {
        SyncTransportCache(false);
        LoadSharedCacheLocked(false);
        std::string ignored;
        if (!EnsureWirelessB87Locked(sess.handle.Get(), ignored)) return false;
        WaitKeysQuiet(200);
    }

    const int hwBri = enabled ? PercentToHwBrightness(brightnessPercent) : 0;
    uint8_t tr = 0, tg = 0, tb = 0;
    ScaleRgbByHwBrightness(r, g, b, hwBri, tr, tg, tb);
    uint8_t sr = 0, sg = 0, sb = 0;
    ResolveStartRgb(sr, sg, sb);
    if (sr == tr && sg == tg && sb == tb && _ramActive) {
        SendSolidRamLocked(sess.handle.Get(), sess.isWired, tr, tg, tb);
        SaveSharedCacheLocked(sess.isWired);
        return true;
    }
    const int maxDiff = std::max({std::abs(int(tr) - int(sr)), std::abs(int(tg) - int(sg)), std::abs(int(tb) - int(sb))});
    const int steps = (maxDiff < 70) ? 7 : 12;
    const int stepMs = (maxDiff < 70) ? 15 : 16;
    const bool ok = FadeSolidRamLocked(sess.handle.Get(), sess.isWired, sr, sg, sb, tr, tg, tb, steps, stepMs, cancel,
                                       myEpoch);
    SaveSharedCacheLocked(sess.isWired);
    return ok;
}

bool ByKeyboardClient::ApplyLighting(bool enabled, const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                                     int brightnessPercent, int speed1to5, std::string& err, CancelToken cancel) {
    const uint32_t myEpoch = BumpSharedEpoch();
    ScopedKeyboardMutex guard;
    if (!guard) {
        err = "键盘总线忙";
        return false;
    }
    if (IsEpochCancelled(myEpoch, cancel)) return true;

    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) {
        err = "键盘未连接";
        return false;
    }

    const int reqEff = ParseModeToEffectId(modeName);
    const int reqHwBri = (enabled && reqEff != 0) ? PercentToHwBrightness(brightnessPercent) : 0;
    const bool needPalData = (reqHwBri > 0) && !IsMulticolorEffect(reqEff);

    auto computeTargetVisualRgb = [&](const std::array<uint8_t, kLedConfigLen>& cfg, uint8_t& tr, uint8_t& tg,
                                      uint8_t& tb) {
        const int eff = static_cast<int>(cfg[10]);
        const int hwBri = (eff >= 1 && eff <= 20) ? std::clamp<int>(cfg[56u + static_cast<size_t>(eff) * 2u], 0, 4) : 0;
        if (!enabled || hwBri <= 0 || eff == 0 || IsKeyTriggeredDarkIdleEffect(eff)) {
            tr = tg = tb = 0;
            return;
        }
        if (IsMulticolorEffect(eff)) {
            ScaleRgbByHwBrightness(0x38, 0xBD, 0xF8, hwBri, tr, tg, tb);
        } else {
            ScaleRgbByHwBrightness(r, g, b, hwBri, tr, tg, tb);
        }
    };

    // Wait out the tail of the 2,010ms RAM watchdog while LEDs remain lit so MCU _a_3 clears
    // back to 0 before 0x04 -> 600ms (2.4G) / 200ms (wired) lockout instead of 3,000ms.
    auto waitWatchdogTailIfNeeded = [&]() -> bool {
        if (_ramActive || _lastRamTxTick == 0) return true;
        while (true) {
            if (IsEpochCancelled(myEpoch, cancel)) return false;
            const ULONGLONG now = GetTickCount64();
            if (now < _lastRamTxTick || (now - _lastRamTxTick) >= kFirmwareRamWatchdogMs) return true;
            Sleep(static_cast<DWORD>(std::min<ULONGLONG>(20ULL, kFirmwareRamWatchdogMs - (now - _lastRamTxTick))));
        }
    };

    if (sess.isWired) {
        SyncTransportCache(true);
        LoadSharedCacheLocked(true);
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
        if (IsEpochCancelled(myEpoch, cancel)) return true;

        std::array<uint8_t, kWiredPaletteLen> pal{};
        if (_hasCachedPal && _cachedPalLen == kWiredPaletteLen) {
            pal = _cachedPal;
        } else if (needPalData) {
            if (!WiredReadValidatedPalette(sess.handle.Get(), pal, 3)) {
                err = "读取有线调色板失败";
                return false;
            }
            _cachedPal = pal;
            _cachedPalLen = kWiredPaletteLen;
            _hasCachedPal = true;
            SaveSharedCacheLocked(true);
        }

        const auto origCfg = cfg;
        bool palChanged = false;
        if (!PatchLedAndPalette(cfg, std::span<uint8_t>(pal.data(), kWiredPaletteLen), enabled, modeName, r, g, b,
                                brightnessPercent, speed1to5, palChanged)) {
            err = "配置块校验失败";
            return false;
        }

        uint8_t tr = 0, tg = 0, tb = 0;
        computeTargetVisualRgb(cfg, tr, tg, tb);
        const bool needWrite = palChanged || cfg != origCfg;
        const bool targetLit = (tr || tg || tb);
        const bool isTurningOff = (reqHwBri == 0);

        if (needWrite) {
            uint8_t sr = 0, sg = 0, sb = 0;
            ResolveStartRgb(sr, sg, sb, origCfg,
                            _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                          : std::span<const uint8_t>{});
            bool wasRamMode = false;
            if (isTurningOff) {
                if (sr || sg || sb) {
                    if (!FadeSolidRamLocked(sess.handle.Get(), true, sr, sg, sb, 0, 0, 0, 12, 18, cancel, myEpoch)) {
                        if (IsEpochCancelled(myEpoch, cancel)) return true;
                    }
                    wasRamMode = true;
                }
            } else if (_ramActive) {
                if (sr || sg || sb) {
                    if (!FadeSolidRamLocked(sess.handle.Get(), true, sr, sg, sb, 0, 0, 0, 12, 18, cancel, myEpoch)) {
                        if (IsEpochCancelled(myEpoch, cancel)) return true;
                    }
                }
                wasRamMode = true;
            } else {
                if (!waitWatchdogTailIfNeeded()) return true;
                wasRamMode = false;
            }
            if (IsEpochCancelled(myEpoch, cancel)) return true;

            if (palChanged) {
                bool palVerified = false;
                for (int attempt = 0; attempt < 2 && !palVerified; ++attempt) {
                    Sleep(attempt == 0 ? 80 : 120);
                    if (!WiredWriteBlock(sess.handle.Get(), kWiredWritePalette, 0, pal.data(), kWiredPaletteLen)) {
                        err = "写入有线调色板失败";
                        continue;
                    }
                    Sleep(50);
                    std::array<uint8_t, kWiredPaletteLen> verifyPal{};
                    if (WiredReadValidatedPalette(sess.handle.Get(), verifyPal, 2)) {
                        bool match = true;
                        for (int eff : kSharedColorEffects) {
                            const size_t rowBase = static_cast<size_t>(eff) * kPaletteColors * 3u;
                            for (size_t i = 0; i < kPaletteColors * 3u; ++i) {
                                if (verifyPal[rowBase + i] != pal[rowBase + i]) {
                                    match = false;
                                    break;
                                }
                            }
                            if (!match) break;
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

            const size_t slotOff = 56u + static_cast<size_t>(cfg[10]) * 2u;
            const auto expectedEff = cfg[10];
            const auto expectedBri = cfg[slotOff];
            const auto expectedSpdCol = cfg[slotOff + 1];
            ULONGLONG tWriteDone = 0;
            if (!WiredWriteAndVerifyLed(
                    sess.handle.Get(), cfg, "写入有线灯效失败", "有线灯效回读校验失败", err,
                    [&](const auto& v) {
                        return v[10] == expectedEff && v[slotOff] == expectedBri && v[slotOff + 1] == expectedSpdCol;
                    },
                    &tWriteDone)) {
                return false;
            }

            if (targetLit && !IsEpochCancelled(myEpoch, cancel)) {
                CatchUnlockAndFadeInLocked(sess.handle.Get(), true, tWriteDone, wasRamMode, tr, tg, tb, cancel,
                                           myEpoch);
            }
        } else if (_ramActive) {
            FadeSolidRamLocked(sess.handle.Get(), true, _ramRgb[0], _ramRgb[1], _ramRgb[2], tr, tg, tb, 10, 16, cancel,
                               myEpoch);
        }

        _ramRgb = {tr, tg, tb};
        _hasVisualRgb = true;
        _ramActive = false;
        SaveSharedCacheLocked(true);
        BuildAndStoreSnapshot(true, cfg);
        return true;
    }

    SyncTransportCache(false);
    LoadSharedCacheLocked(false);
    if (!EnsureWirelessB87Locked(sess.handle.Get(), err)) return false;
    SaveSharedCacheLocked(false);

    std::vector<uint8_t> liveCfgVec;
    if (!ReadBlockLocked(sess.handle.Get(), kCmdReadLed, liveCfgVec, kLedConfigLen, 2) ||
        !ValidateLedConfig(liveCfgVec, true)) {
        err = "键盘休眠或读取校验失败";
        return false;
    }
    if (IsEpochCancelled(myEpoch, cancel)) return true;

    std::array<uint8_t, kLedConfigLen> cfg{};
    std::memcpy(cfg.data(), liveCfgVec.data(), kLedConfigLen);
    const auto origCfg = cfg;

    std::array<uint8_t, kPaletteLen> pal{};
    if (_hasCachedPal && _cachedPalLen == kPaletteLen) {
        std::memcpy(pal.data(), _cachedPal.data(), kPaletteLen);
    } else if (needPalData) {
        Sleep(80);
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
        SaveSharedCacheLocked(false);
    }

    bool palChanged = false;
    if (!PatchLedAndPalette(cfg, std::span<uint8_t>(pal.data(), kPaletteLen), enabled, modeName, r, g, b,
                            brightnessPercent, speed1to5, palChanged)) {
        err = "灯效配置校验失败";
        return false;
    }

    uint8_t tr = 0, tg = 0, tb = 0;
    computeTargetVisualRgb(cfg, tr, tg, tb);
    const bool needWrite = palChanged || cfg != origCfg;
    const bool targetLit = (tr || tg || tb);
    const bool isTurningOff = (reqHwBri == 0);

    if (needWrite) {
        WaitKeysQuiet(300);
        uint8_t sr = 0, sg = 0, sb = 0;
        ResolveStartRgb(sr, sg, sb, origCfg,
                        _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                      : std::span<const uint8_t>{});
        bool wasRamMode = false;
        if (isTurningOff) {
            if (sr || sg || sb) {
                if (!FadeSolidRamLocked(sess.handle.Get(), false, sr, sg, sb, 0, 0, 0, 12, 18, cancel, myEpoch)) {
                    if (IsEpochCancelled(myEpoch, cancel)) return true;
                }
                wasRamMode = true;
            }
        } else if (_ramActive) {
            if (sr || sg || sb) {
                if (!FadeSolidRamLocked(sess.handle.Get(), false, sr, sg, sb, 0, 0, 0, 12, 18, cancel, myEpoch)) {
                    if (IsEpochCancelled(myEpoch, cancel)) return true;
                }
            }
            wasRamMode = true;
        } else {
            if (!waitWatchdogTailIfNeeded()) return true;
            wasRamMode = false;
        }
        if (IsEpochCancelled(myEpoch, cancel)) return true;

        if (palChanged) {
            Sleep(40);
            if (!WriteBlockLocked(sess.handle.Get(), kCmdSetPalette, pal, err)) return false;
            std::memcpy(_cachedPal.data(), pal.data(), kPaletteLen);
            _cachedPalLen = kPaletteLen;
            _hasCachedPal = true;
            Sleep(120);
        }

        if (!palChanged && wasRamMode) Sleep(25);
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetLed, cfg, err)) return false;
        const ULONGLONG tWriteDone = GetTickCount64();

        if (targetLit && !IsEpochCancelled(myEpoch, cancel)) {
            CatchUnlockAndFadeInLocked(sess.handle.Get(), false, tWriteDone, wasRamMode, tr, tg, tb, cancel, myEpoch);
        }
    } else if (_ramActive) {
        WaitKeysQuiet(200);
        FadeSolidRamLocked(sess.handle.Get(), false, _ramRgb[0], _ramRgb[1], _ramRgb[2], tr, tg, tb, 10, 16, cancel,
                           myEpoch);
    }

    _ramRgb = {tr, tg, tb};
    _hasVisualRgb = true;
    _ramActive = false;
    SaveSharedCacheLocked(false);
    BuildAndStoreSnapshot(false, cfg);
    return true;
}

bool ByKeyboardClient::ApplySettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, int debounceLevel,
                                     std::string& err) {
    const uint32_t myEpoch = BumpSharedEpoch();
    ScopedKeyboardMutex guard;
    if (!guard) {
        err = "键盘总线忙";
        return false;
    }
    if (IsEpochCancelled(myEpoch, {})) return true;

    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) {
        err = "键盘未连接";
        return false;
    }

    const uint8_t sleepUnits = static_cast<uint8_t>(std::clamp(sleepMinutes, 0, 20) * 2);
    const uint8_t debounceByte = static_cast<uint8_t>(std::clamp(debounceLevel, 1, 8) - 1);

    auto waitWatchdogTailIfNeeded = [&]() -> bool {
        if (_ramActive || _lastRamTxTick == 0) return true;
        while (true) {
            if (IsEpochCancelled(myEpoch, {})) return false;
            const ULONGLONG now = GetTickCount64();
            if (now < _lastRamTxTick || (now - _lastRamTxTick) >= kFirmwareRamWatchdogMs) return true;
            Sleep(static_cast<DWORD>(std::min<ULONGLONG>(20ULL, kFirmwareRamWatchdogMs - (now - _lastRamTxTick))));
        }
    };

    if (sess.isWired) {
        SyncTransportCache(true);
        LoadSharedCacheLocked(true);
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
        cfg[3] = debounceByte;
        cfg[15] = winKeyLocked ? 1u : 0u;
        cfg[24] = sleepUnits;
        cfg[26] = knobLightingMode ? 1u : 0u;

        if (cfg != origCfg) {
            uint8_t sr = 0, sg = 0, sb = 0;
            ResolveStartRgb(sr, sg, sb, origCfg,
                            _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                          : std::span<const uint8_t>{});
            bool wasRamMode = false;
            if (_ramActive) {
                if (sr || sg || sb) FadeSolidRamLocked(sess.handle.Get(), true, sr, sg, sb, 0, 0, 0, 10, 16, {}, myEpoch);
                wasRamMode = true;
            } else if (!waitWatchdogTailIfNeeded()) {
                return true;
            }
            const uint8_t expDeb = cfg[3], expWin = cfg[15], expSleep = cfg[24], expKnob = cfg[26];
            ULONGLONG tWriteDone = 0;
            if (!WiredWriteAndVerifyLed(
                    sess.handle.Get(), cfg, "写入键盘设置失败", "键盘设置回读校验失败", err,
                    [&](const auto& v) {
                        return v[3] == expDeb && v[15] == expWin && v[24] == expSleep && v[26] == expKnob;
                    },
                    &tWriteDone)) {
                return false;
            }
            if ((sr || sg || sb) && !IsEpochCancelled(myEpoch, {})) {
                CatchUnlockAndFadeInLocked(sess.handle.Get(), true, tWriteDone, wasRamMode, sr, sg, sb, {}, myEpoch);
            }
            _ramRgb = {sr, sg, sb};
            _hasVisualRgb = true;
            _ramActive = false;
            SaveSharedCacheLocked(true);
        }
        BuildAndStoreSnapshot(true, cfg);
        return true;
    }

    SyncTransportCache(false);
    LoadSharedCacheLocked(false);
    if (!EnsureWirelessB87Locked(sess.handle.Get(), err)) return false;

    std::vector<uint8_t> liveCfgVec;
    if (!ReadBlockLocked(sess.handle.Get(), kCmdReadLed, liveCfgVec, kLedConfigLen, 2) ||
        !ValidateLedConfig(liveCfgVec, true)) {
        err = "键盘休眠或读取校验失败";
        return false;
    }
    std::array<uint8_t, kLedConfigLen> cfg{};
    std::memcpy(cfg.data(), liveCfgVec.data(), kLedConfigLen);
    const auto origCfg = cfg;
    cfg[3] = debounceByte;
    cfg[15] = winKeyLocked ? 1u : 0u;
    cfg[24] = sleepUnits;
    cfg[26] = knobLightingMode ? 1u : 0u;

    if (cfg != origCfg) {
        WaitKeysQuiet(300);
        uint8_t sr = 0, sg = 0, sb = 0;
        ResolveStartRgb(sr, sg, sb, origCfg,
                        _hasCachedPal ? std::span<const uint8_t>(_cachedPal.data(), _cachedPalLen)
                                      : std::span<const uint8_t>{});
        bool wasRamMode = false;
        if (_ramActive) {
            if (sr || sg || sb) FadeSolidRamLocked(sess.handle.Get(), false, sr, sg, sb, 0, 0, 0, 10, 16, {}, myEpoch);
            wasRamMode = true;
            Sleep(25);
        } else if (!waitWatchdogTailIfNeeded()) {
            return true;
        }
        if (!WriteBlockLocked(sess.handle.Get(), kCmdSetLed, cfg, err)) return false;
        const ULONGLONG tWriteDone = GetTickCount64();
        if ((sr || sg || sb) && !IsEpochCancelled(myEpoch, {})) {
            CatchUnlockAndFadeInLocked(sess.handle.Get(), false, tWriteDone, wasRamMode, sr, sg, sb, {}, myEpoch);
        }
        _ramRgb = {sr, sg, sb};
        _hasVisualRgb = true;
        _ramActive = false;
        SaveSharedCacheLocked(false);
    }

    BuildAndStoreSnapshot(false, cfg);
    return true;
}

bool ByKeyboardClient::FlashLowBatteryAlert() {
    BumpSharedEpoch();
    ScopedKeyboardMutex guard(400);
    if (!guard) return false;
    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) return false;

    if (sess.isWired) {
        SyncTransportCache(true);
        LoadSharedCacheLocked(true);
        if (!_hasCachedWiredIdentity || _cachedWiredIdentity.family != KeyboardFamily::IlovbeeB87) return false;
    } else {
        SyncTransportCache(false);
        LoadSharedCacheLocked(false);
        std::string ignored;
        if (!EnsureWirelessB87Locked(sess.handle.Get(), ignored)) return false;
        WaitKeysQuiet(300);
    }

    // Two gentle red breathing pulses on number row '1'..'0' in volatile RAM (zero Flash writes).
    SendSolidRamLocked(sess.handle.Get(), sess.isWired, 0, 0, 0);
    Sleep(30);
    constexpr int kHalfSteps = 7;
    constexpr ULONGLONG kStepMs = 38;
    for (int pulse = 0; pulse < 2; ++pulse) {
        const ULONGLONG pulseStart = GetTickCount64();
        uint8_t lastR = 255, lastG = 255, lastB = 255;
        for (int step = 1; step <= kHalfSteps * 2; ++step) {
            const double p = (step <= kHalfSteps) ? (static_cast<double>(step) / kHalfSteps)
                                                  : (static_cast<double>(kHalfSteps * 2 - step) / kHalfSteps);
            const double e = p * p * (3.0 - 2.0 * p);
            const uint8_t rr = static_cast<uint8_t>(std::lround(0xEF * e));
            const uint8_t rg = static_cast<uint8_t>(std::lround(0x28 * e));
            const uint8_t rb = static_cast<uint8_t>(std::lround(0x28 * e));
            if (rr != lastR || rg != lastG || rb != lastB) {
                if (!SendPerKeyRamLocked(sess.handle.Get(), sess.isWired, rr, rg, rb, kNumberRowLeds)) return false;
                lastR = rr;
                lastG = rg;
                lastB = rb;
            }
            const ULONGLONG target = pulseStart + static_cast<ULONGLONG>(step) * kStepMs;
            const ULONGLONG now = GetTickCount64();
            if (now < target) Sleep(static_cast<DWORD>(target - now));
        }
        if (pulse == 0) Sleep(70);
    }
    _ramActive = false;
    SaveSharedCacheLocked(sess.isWired);
    return true;
}

} // namespace checore
