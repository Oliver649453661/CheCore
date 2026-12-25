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
constexpr wchar_t kKbCacheShmName[] = L"Local\\CheCore_KbCache_Shm_v3";
constexpr uint32_t kKbCacheMagic = 0x434B4233u; // 'CKB3'
constexpr uint32_t kKbCacheVersion = 3u;

#pragma pack(push, 4)
struct SharedKbCache {
    uint32_t magic;
    uint32_t version;
    volatile LONG commitEpoch;
    uint8_t isWired;
    uint8_t hasPal;
    uint16_t palLen;
    uint8_t pal[ByKeyboardClient::kWiredPaletteLen];
    uint8_t hasWirelessId;
    uint8_t wirelessModel[6];
    char wirelessFw[16];
    uint8_t pad[1];
    ULONGLONG lastRamTxTick;
    ULONGLONG lastWriteTick;
};
#pragma pack(pop)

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

struct KbSharedCacheHolder {
    std::mutex initMtx;
    HANDLE mapping = nullptr;
    SharedKbCache* view = nullptr;
    std::atomic<bool> ready{false};

    SharedKbCache* Get() {
        if (ready.load(std::memory_order_acquire)) return view;
        SharedKbCache* v = nullptr;
        {
            std::lock_guard<std::mutex> lk(initMtx);
            if (ready.load(std::memory_order_relaxed)) return view;
            if (!mapping) {
                mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedKbCache),
                                             kKbCacheShmName);
                if (!mapping) return nullptr;
            }
            if (!view) {
                view = static_cast<SharedKbCache*>(
                    MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedKbCache)));
                if (!view) return nullptr;
            }
            v = view;
        }
        const bool headerOk =
            InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&v->magic), 0, 0) ==
                static_cast<LONG>(kKbCacheMagic) &&
            (MemoryBarrier(), v->version == kKbCacheVersion);
        if (!headerOk) {
            ScopedKeyboardMutex guard(1000);
            if (!guard) return nullptr;
            if (InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(&v->magic), 0, 0) !=
                    static_cast<LONG>(kKbCacheMagic) ||
                v->version != kKbCacheVersion) {
                const LONG preservedEpoch = InterlockedCompareExchange(&v->commitEpoch, 0, 0);
                InterlockedExchange(reinterpret_cast<volatile LONG*>(&v->magic), 0);
                MemoryBarrier();
                std::memset(v, 0, sizeof(SharedKbCache));
                v->commitEpoch = preservedEpoch;
                v->version = kKbCacheVersion;
                MemoryBarrier();
                InterlockedExchange(reinterpret_cast<volatile LONG*>(&v->magic), static_cast<LONG>(kKbCacheMagic));
            }
        }
        ready.store(true, std::memory_order_release);
        return v;
    }

    ~KbSharedCacheHolder() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
    }
};

SharedKbCache* GetKbSharedCache() {
    static KbSharedCacheHolder holder;
    return holder.Get();
}

std::atomic<uint32_t> gLocalKbEpoch{1};

bool ReadExactPacket20(HANDLE h, uint8_t rx[ByKeyboardClient::kPacketLen], DWORD timeoutMs) {
    DWORD rd = 0;
    return hid::ReadReport(h, rx, ByKeyboardClient::kPacketLen, timeoutMs, &rd) &&
           rd == ByKeyboardClient::kPacketLen;
}

bool IsTrackedKeyboardVk(int vk) {
    // Only check real physical keyboard keys; ignore mouse buttons, toggle locks,
    // IME/packet pseudo-keys and unassigned OEM ranges that can report spurious bits.
    if (vk < 0x08 || vk > 0xDF) return false;
    if (vk == 0x0A || vk == 0x0B || vk == 0x0E || vk == 0x0F) return false;
    if (vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL) return false;
    if (vk >= 0x15 && vk <= 0x1F) return false;
    if (vk >= 0x3A && vk <= 0x40) return false;
    if (vk == 0x5E || (vk >= 0x88 && vk <= 0x8F) || (vk >= 0x92 && vk <= 0x9F)) return false;
    if (vk == 0xB8 || vk == 0xB9 || (vk >= 0xC1 && vk <= 0xDA)) return false;
    return true;
}

bool IsAnyKeyDownNow() {
    for (int vk = 0x08; vk <= 0xDF; ++vk) {
        if (!IsTrackedKeyboardVk(vk)) continue;
        if ((GetAsyncKeyState(vk) & 0x8000) != 0) return true;
    }
    return false;
}

bool FullscreenForeground() {
    const HWND w = GetForegroundWindow();
    if (!w || w == GetShellWindow() || w == GetDesktopWindow() || IsIconic(w)) return false;
    MONITORINFO mon{};
    mon.cbSize = sizeof(mon);
    RECT client{};
    if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mon) || !GetClientRect(w, &client))
        return false;
    POINT origin{};
    if (!ClientToScreen(w, &origin)) return false;
    const auto& area = mon.rcMonitor;
    if (origin.x > area.left || origin.y > area.top || origin.x + client.right < area.right ||
        origin.y + client.bottom < area.bottom)
        return false;
    wchar_t name[48]{};
    GetClassNameW(w, name, 48);
    return std::wcscmp(name, L"Progman") != 0 && std::wcscmp(name, L"WorkerW") != 0;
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
        if (rep[0] != kWiredReportId || rep[1] != cmd || rep[2] != sub) continue;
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

std::array<uint8_t, ByKeyboardClient::kPacketLen> ByKeyboardClient::BuildRamNumberRowPacket(uint8_t r, uint8_t g,
                                                                                            uint8_t b) {
    // Fits all 10 number-row LEDs in one atomic 14-byte 0x88 sub=1 payload.
    std::array<uint8_t, kChunkMax> payload{};
    payload[0] = r;
    payload[1] = g;
    payload[2] = b;
    payload[3] = static_cast<uint8_t>(kNumberRowLeds.size());
    std::copy(kNumberRowLeds.begin(), kNumberRowLeds.end(), payload.begin() + 4);
    return BuildPacket(kCmdRamLed, 1, 0, 1, payload);
}

std::array<uint8_t, 520> ByKeyboardClient::BuildWiredRamNumberRowFrame(uint8_t r, uint8_t g, uint8_t b) {
    std::array<uint8_t, kWiredFeatureLen> req{};
    req[0] = kWiredReportId;
    req[1] = kWiredRamLed;
    req[2] = 0;
    req[4] = 1;
    constexpr size_t kFrameBytes = 126 * 3;
    req[6] = static_cast<uint8_t>(kFrameBytes & 0xFF);
    req[7] = static_cast<uint8_t>((kFrameBytes >> 8) & 0xFF);
    for (uint8_t slot : kNumberRowLeds) {
        const size_t off = 8u + static_cast<size_t>(slot) * 3u;
        req[off] = r;
        req[off + 1] = g;
        req[off + 2] = b;
    }
    return req;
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

bool ByKeyboardClient::IsSpectrumEffect(int effectId) {
    return effectId == 3 || effectId == 11 || effectId == 15 || effectId == 16 || effectId == 17;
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
                                       KeyboardSnapshot& out, bool* outKnownColor) {
    if (outKnownColor) *outKnownColor = false;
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

    bool knownColor = (eff <= 0 || out.brightness == 0 || IsSpectrumEffect(eff));
    if (out.colorSlot >= 0 && out.colorSlot < int(kPaletteColors) && eff >= 0 && eff < int(kPaletteCount) &&
        pal.size() >= kPaletteLen) {
        const size_t off = static_cast<size_t>(eff) * kPaletteColors * 3u + static_cast<size_t>(out.colorSlot) * 3u;
        out.activeColorHex = FormatRgbHex(pal[off], pal[off + 1], pal[off + 2]);
        knownColor = true;
    } else if (out.colorSlot == 7) {
        out.activeColorHex = "#38BDF8";
        knownColor = true;
    } else {
        out.activeColorHex.clear();
    }
    if (outKnownColor) *outKnownColor = knownColor;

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

    const bool multicolor = IsSpectrumEffect(targetEff);
    uint8_t colorSlot = multicolor ? 7u : 0u;
    const size_t slotOff = 56u + static_cast<size_t>(targetEff) * 2u;

    if (!multicolor && hwBri > 0) {
        // Only the selected row determines this effect's colour. Preserve the
        // current slot on a duplicate match to avoid a redundant config write.
        int hitSlot = -1;
        const int current = cfg[slotOff + 1] & 0x0F;
        for (int i = 0; i < int(kPaletteColors); ++i) {
            const int s = (current + i) % int(kPaletteColors);
            const size_t off = (targetEff * kPaletteColors + s) * 3;
            if (pal[off] == r && pal[off + 1] == g && pal[off + 2] == b) {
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

bool ByKeyboardClient::WaitKeysQuietCancellable(DWORD maxWaitMs, CancelToken cancel, uint32_t epoch) const {
    const ULONGLONG deadline = GetTickCount64() + maxWaitMs;
    while (!IsEpochCancelled(epoch, cancel)) {
        if (!IsAnyKeyDownNow()) return true;
        if (GetTickCount64() >= deadline) return false;
        Sleep(15);
    }
    return false;
}

bool ByKeyboardClient::IsUserIdleBeyond(DWORD thresholdMs) {
    LASTINPUTINFO lii{};
    lii.cbSize = sizeof(lii);
    if (!GetLastInputInfo(&lii)) return false;
    return (GetTickCount() - lii.dwTime) >= thresholdMs;
}

void ByKeyboardClient::SyncTransportCache(bool isWired) {
    if (_cachedTransportWired == isWired) return;
    _cachedTransportWired = isWired;
    _hasCachedPal = false;
    _cachedPalLen = 0;
    _lastRamTxTick = _lastWriteTick = 0;
}

void ByKeyboardClient::ApplyPendingPanelSyncLocked() {
    KeyboardSnapshot synced;
    {
        std::lock_guard<std::mutex> lk(_cacheLock);
        if (!_panelSyncPending) return;
        _panelSyncPending = false;
        if (!_hasLastSnapshot) return;
        synced = _lastSnapshot;
    }
    if (!synced.connected || synced.isBluetooth || synced.identity.family != KeyboardFamily::IlovbeeB87) return;
    SyncTransportCache(synced.isWired);
}

void ByKeyboardClient::LoadSharedCacheLocked(bool isWired) {
    auto* c = GetKbSharedCache();
    if (c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion && (c->isWired != 0) == isWired) {
        const size_t expected = isWired ? kWiredPaletteLen : kPaletteLen;
        _hasCachedPal = c->hasPal && c->palLen == expected &&
                        ValidatePalette(std::span<const uint8_t>(c->pal, expected), isWired);
        _cachedPalLen = _hasCachedPal ? expected : 0;
        if (_hasCachedPal) std::memcpy(_cachedPal.data(), c->pal, expected);
        if (!isWired && c->hasWirelessId && !_hasCachedWirelessIdentity && MatchesB87Model(c->wirelessModel)) {
            std::memcpy(_cachedWirelessIdentity.modelCode, c->wirelessModel, 6);
            _cachedWirelessIdentity.family = KeyboardFamily::IlovbeeB87;
            _cachedWirelessIdentity.finish = KeyboardFinish::BeeForest;
            _cachedWirelessIdentity.firmwareVersion.assign(c->wirelessFw, strnlen(c->wirelessFw, sizeof(c->wirelessFw)));
            _hasCachedWirelessIdentity = true;
        }
        _lastRamTxTick = c->lastRamTxTick;
        _lastWriteTick = c->lastWriteTick;
    }
    const auto now = GetTickCount64();
    if (_lastRamTxTick > now || now - _lastRamTxTick >= kRamSettleMs) _lastRamTxTick = 0;
    if (_lastWriteTick > now || now >= WriteReadyAt(0, _lastWriteTick, isWired)) _lastWriteTick = 0;
}

void ByKeyboardClient::SaveSharedCacheLocked(bool isWired) {
    auto* c = GetKbSharedCache();
    if (!c || c->magic != kKbCacheMagic || c->version != kKbCacheVersion) return;
    c->isWired = isWired;
    c->hasPal = _hasCachedPal && _cachedPalLen == (isWired ? kWiredPaletteLen : kPaletteLen);
    c->palLen = c->hasPal ? static_cast<uint16_t>(_cachedPalLen) : 0;
    if (c->hasPal) std::memcpy(c->pal, _cachedPal.data(), _cachedPalLen);
    c->hasWirelessId = !isWired && _hasCachedWirelessIdentity &&
                       _cachedWirelessIdentity.family == KeyboardFamily::IlovbeeB87;
    if (c->hasWirelessId) {
        std::memcpy(c->wirelessModel, _cachedWirelessIdentity.modelCode, 6);
        std::snprintf(c->wirelessFw, sizeof(c->wirelessFw), "%s", _cachedWirelessIdentity.firmwareVersion.c_str());
    }
    c->lastRamTxTick = _lastRamTxTick;
    c->lastWriteTick = _lastWriteTick;
}

uint32_t ByKeyboardClient::ReserveEpoch() {
    if (auto* c = GetKbSharedCache(); c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion) {
        return static_cast<uint32_t>(InterlockedIncrement(&c->commitEpoch));
    }
    return gLocalKbEpoch.fetch_add(1, std::memory_order_relaxed) + 1u;
}

uint32_t ByKeyboardClient::CurrentEpoch() {
    if (auto* c = GetKbSharedCache(); c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion) {
        return static_cast<uint32_t>(InterlockedCompareExchange(&c->commitEpoch, 0, 0));
    }
    return gLocalKbEpoch.load(std::memory_order_relaxed);
}

bool ByKeyboardClient::IsEpochCancelled(uint32_t myEpoch, CancelToken cancel) const {
    if (cancel.Cancelled()) return true;
    if (myEpoch == 0) return false;
    if (auto* c = GetKbSharedCache(); c && c->magic == kKbCacheMagic && c->version == kKbCacheVersion) {
        return static_cast<uint32_t>(InterlockedCompareExchange(&c->commitEpoch, 0, 0)) != myEpoch;
    }
    return gLocalKbEpoch.load(std::memory_order_relaxed) != myEpoch;
}

bool ByKeyboardClient::WaitUntil(ULONGLONG target, CancelToken cancel, uint32_t epoch) const {
    while (!IsEpochCancelled(epoch, cancel)) {
        const auto now = GetTickCount64();
        if (now >= target) return true;
        Sleep(static_cast<DWORD>(std::min<ULONGLONG>(16, target - now)));
    }
    return false;
}

bool ByKeyboardClient::PrepareWriteLocked(CancelToken cancel, uint32_t epoch) {
    // Space back-to-back flash writes and let any transient low-battery alert
    // RAM override expire so firmware never triggers its 3,000ms _a_3 lockout.
    return WaitUntil(WriteReadyAt(_lastRamTxTick, _lastWriteTick, _cachedTransportWired), cancel, epoch);
}

void ByKeyboardClient::NoteWriteLocked(bool isWired) {
    _lastWriteTick = GetTickCount64();
    SaveSharedCacheLocked(isWired);
}

ByKeyboardClient::Lighting ByKeyboardClient::Lighting::FromRequest(const LightingRequest& req) {
    const bool sync = req.syncKbWithMotherboard;
    const bool on = req.lightsEnabled && req.kbEnabled;
    Rgb rgb{};
    AppConfig::ParseHexRgb(sync ? req.mbColorHex : req.kbColorHex, rgb[0], rgb[1], rgb[2]);
    const int speed = sync ? 1 + (std::clamp(req.mbSpeed, 1, 6) - 1) * 4 / 5 : std::clamp(req.kbSpeed, 1, 5);
    return {on, on ? (sync ? req.mbMode : req.kbMode) : "Off", rgb,
            on ? (sync ? req.mbBrightness : req.kbBrightness) : 0, speed};
}

void ByKeyboardClient::SeedFromSnapshot(const KeyboardSnapshot& snap) {
    std::lock_guard<std::mutex> lk(_cacheLock);
    if (_hasLastSnapshot) return;
    _lastSnapshot = snap;
    _hasLastSnapshot = true;
    _panelSyncPending = false;
    _cachedTransportWired = snap.isWired;
}

void ByKeyboardClient::StoreLastSnapshot(const KeyboardSnapshot& snap) {
    std::lock_guard<std::mutex> lk(_cacheLock);
    _lastSnapshot = snap;
    _hasLastSnapshot = true;
    _panelSyncPending = false;
}

void ByKeyboardClient::SyncPanelSnapshot(const KeyboardSnapshot& snap) {
    // Adopt fresh keyboard telemetry read back by the panel, including wake/sleep/transport switches.
    std::lock_guard<std::mutex> lk(_cacheLock);
    if (!snap.connected && !snap.asleep) {
        _lastSnapshot = snap;
        _hasLastSnapshot = false;
        _panelSyncPending = false;
        return;
    }
    if (snap.identity.family != KeyboardFamily::IlovbeeB87 && !snap.isBluetooth) return;
    auto& dst = _lastSnapshot;
    if (!_hasLastSnapshot || dst.connected != snap.connected || dst.asleep != snap.asleep ||
        dst.isBluetooth != snap.isBluetooth || dst.isWired != snap.isWired ||
        dst.identity.family != snap.identity.family) {
        dst = snap;
        _hasLastSnapshot = true;
        _panelSyncPending = true;
        return;
    }
    if (snap.hasLighting) {
        if (!snap.activeColorHex.empty() || dst.effectId != snap.effectId || dst.colorSlot != snap.colorSlot) {
            dst.activeColorHex = snap.activeColorHex;
        }
        dst.hasLighting = true;
        dst.effectId = snap.effectId;
        dst.brightness = snap.brightness;
        dst.speed = snap.speed;
        dst.colorSlot = snap.colorSlot;
    }
    if (snap.hasSettings) {
        dst.hasSettings = true;
        dst.sleepMinutes = snap.sleepMinutes;
        dst.knobLightingMode = snap.knobLightingMode;
        dst.winKeyLocked = snap.winKeyLocked;
        dst.debounceLevel = snap.debounceLevel;
        dst.osMode = snap.osMode;
    }
    _panelSyncPending = true;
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
    SaveSharedCacheLocked(isWired);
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

    auto wiredList = hid::EnumerateByVidMetadata(kWiredVid, kWiredPid);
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

    auto wirelessList = hid::EnumerateByVidMetadata(kWirelessVid, kWirelessPid);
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
        Sleep(25);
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
            if (!ReadExactPacket20(h, rx, i == 0 ? 320 : 80)) break;
            KeyboardIdentity decoded = DecodeIdentityReply(rx);
            const bool anyModelByte = std::any_of(std::begin(decoded.modelCode), std::end(decoded.modelCode),
                                                  [](uint8_t b) { return b != 0; });
            if (decoded.family != KeyboardFamily::Unknown || anyModelByte) {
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
        if (!ReadExactPacket20(h, rx, i == 0 ? 450 : 120)) break;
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
            if (!ReadExactPacket20(h, rx, tries == 0 ? 450 : 180)) break;
            if (rx[0] != kReportId || rx[1] != readCmd) continue;
            if (rx[19] != Checksum(std::span<const uint8_t>(rx, 19))) continue;
            if (rx[2] & 0x80u) break;
            const int pktTotal = static_cast<int>(rx[2] & 0x7Fu);
            const int idx = static_cast<int>(rx[3]);
            const int dlen = static_cast<int>(rx[4] & 0x0Fu);
            if (pktTotal <= 0 || pktTotal > 64 || idx >= pktTotal || dlen > int(kChunkMax)) continue;
            if (total != -1 && pktTotal != total) continue;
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
                if (!ReadExactPacket20(h, rx, 350)) break;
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
        if (idx + 1 < nPkg) Sleep(6);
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
    auto wiredList = hid::EnumerateByVidMetadata(kWiredVid, kWiredPid);
    for (const auto& d : wiredList) {
        if (d.productId == kWiredPid && d.usagePage == 0xFF00 && d.usage == 0x01 &&
            d.featureReportLength == kWiredFeatureLen) {
            return true;
        }
    }
    return false;
}

bool ByKeyboardClient::IsWirelessReceiverPresent() {
    auto list = hid::EnumerateByVidMetadata(kWirelessVid, kWirelessPid);
    for (const auto& d : list) {
        if (d.productId == kWirelessPid && d.usagePage == 0xFF02 && d.usage == 0x0002 &&
            d.inputReportLength == kPacketLen && d.outputReportLength == kPacketLen) {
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
    ApplyPendingPanelSyncLocked();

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

    // Warm polls on an already-verified keyboard check OS handle / metadata presence only:
    // avoids wired Feature LED blinks and 2.4G half-duplex RF keystroke / link collisions.
    if (!forceRescan) {
        KeyboardSnapshot cached;
        if (LastKnownSnapshot(cached) && cached.connected) {
            if (cached.isWired) {
                if (!_cachedWiredPath.empty() && _hasCachedWiredIdentity) {
                    UniqueHandle h = hid::OpenSync(_cachedWiredPath);
                    if (h.Valid()) return cached;
                    _cachedWiredPath.clear();
                    _hasCachedWiredIdentity = false;
                } else if (IsWiredDevicePresent()) {
                    return cached;
                }
            } else if (!cached.isBluetooth) {
                if (!IsWiredDevicePresent()) {
                    if (!_cachedWirelessPath.empty() && _hasCachedWirelessIdentity) {
                        UniqueHandle h = hid::OpenOverlapped(_cachedWirelessPath);
                        if (h.Valid()) return cached;
                        _cachedWirelessPath.clear();
                        _hasCachedWirelessIdentity = false;
                    } else if (IsWirelessReceiverPresent()) {
                        return cached;
                    }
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
        SyncTransportCache(true);
        LoadSharedCacheLocked(true);
        if (_lastWriteTick) WaitUntil(WriteReadyAt(0, _lastWriteTick, true), {}, 0);
        std::array<uint8_t, kLedConfigLen> cfg{};
        if (WiredReadValidatedLed(sess.handle.Get(), cfg, 3)) {
            if (forceRescan || !_hasCachedPal) {
                std::array<uint8_t, kWiredPaletteLen> pal{};
                if (WiredReadValidatedPalette(sess.handle.Get(), pal, 3)) {
                    _cachedPal = pal;
                    _cachedPalLen = kWiredPaletteLen;
                    _hasCachedPal = true;
                }
            }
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
    if (_lastWriteTick) WaitUntil(WriteReadyAt(0, _lastWriteTick, false), {}, 0);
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
        StoreLastSnapshot(snap);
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
        return BuildAndStoreSnapshot(false, cfgVec);
    }

    if (tryBluetoothFallback()) return snap;
    snap.asleep = true;
    snap.connected = false;
    carryPreviousLightingAndSettings(snap);
    StoreLastSnapshot(snap);
    return snap;
}

bool ByKeyboardClient::ReadPaletteLocked(const HidSession& sess) {
    if (sess.isWired) {
        if (!WiredReadValidatedPalette(sess.handle.Get(), _cachedPal)) return false;
        _cachedPalLen = kWiredPaletteLen;
    } else {
        Sleep(60);
        std::vector<uint8_t> live;
        if (!ReadBlockLocked(sess.handle.Get(), kCmdReadPalette, live, kPaletteLen, 2) || !ValidatePalette(live))
            return false;
        std::copy(live.begin(), live.end(), _cachedPal.begin());
        _cachedPalLen = kPaletteLen;
    }
    _hasCachedPal = true;
    SaveSharedCacheLocked(sess.isWired);
    return true;
}

bool ByKeyboardClient::WritePaletteLocked(const HidSession& sess, std::span<const uint8_t> palette, std::string& err) {
    const auto h = sess.handle.Get();
    if (palette.size() != (sess.isWired ? kWiredPaletteLen : kPaletteLen) || !ValidatePalette(palette, sess.isWired)) {
        err = "调色板型号或长度错误";
        return false;
    }
    // Invalidate before the first packet. Never reuse a partially transferred palette.
    _hasCachedPal = false;
    _cachedPalLen = 0;
    SaveSharedCacheLocked(sess.isWired);
    if (sess.isWired) {
        bool verified = false;
        for (int attempt = 0; attempt < 2 && !verified; ++attempt) {
            Sleep(attempt == 0 ? 80 : 120);
            if (!WiredWriteBlock(h, kWiredWritePalette, 0, palette.data(), palette.size())) continue;
            Sleep(50);
            std::array<uint8_t, kWiredPaletteLen> actual{};
            verified = WiredReadValidatedPalette(h, actual, 2) && std::equal(palette.begin(), palette.end(), actual.begin());
        }
        if (!verified) {
            err = "有线调色板写入或校验失败";
            return false;
        }
    } else {
        Sleep(40);
        if (!WriteBlockLocked(h, kCmdSetPalette, palette, err)) return false;
        Sleep(180);
    }
    std::copy(palette.begin(), palette.end(), _cachedPal.begin());
    _cachedPalLen = palette.size();
    _hasCachedPal = true;
    SaveSharedCacheLocked(sess.isWired);
    return true;
}

bool ByKeyboardClient::ApplyLighting(const Lighting& light, std::string& err, CancelToken cancel,
                                     uint32_t reservedEpoch) {
    if (cancel.Cancelled()) return false;
    const auto epoch = reservedEpoch ? reservedEpoch : ReserveEpoch();
    return Commit(&light, nullptr, err, cancel, epoch);
}

bool ByKeyboardClient::ApplySettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, int debounceLevel,
                                     std::string& err) {
    const Settings settings{sleepMinutes, knobLightingMode, winKeyLocked, debounceLevel};
    // A lighting request must not cancel an independent settings write or vice versa.
    return Commit(nullptr, &settings, err, {}, 0);
}

bool ByKeyboardClient::Commit(const Lighting* light, const Settings* settings, std::string& err, CancelToken cancel,
                              uint32_t epoch) {
    err.clear();
    if (IsEpochCancelled(epoch, cancel)) return false;
    ScopedKeyboardMutex guard(4000);
    if (!guard) {
        err = "键盘总线忙";
        return false;
    }
    if (IsEpochCancelled(epoch, cancel)) return false;
    ApplyPendingPanelSyncLocked();
    HidSession sess;
    bool receiverFound = false;
    if (!AcquireSession(false, sess, receiverFound)) {
        err = "键盘未连接";
        return false;
    }
    const bool wired = sess.isWired;
    const auto h = sess.handle.Get();
    SyncTransportCache(wired);
    LoadSharedCacheLocked(wired);
    if (wired && (!_hasCachedWiredIdentity || _cachedWiredIdentity.family != KeyboardFamily::IlovbeeB87)) {
        err = "不支持写入此有线型号";
        return false;
    }
    // Wait for any previous flash commit lockout to finish BEFORE issuing any
    // new HID/RF read (0x05/0x44/0x84) so the SH68F90 MCU is never hammered mid-write.
    if (_lastWriteTick && !WaitUntil(WriteReadyAt(0, _lastWriteTick, wired), cancel, epoch)) return false;
    if (!wired && !EnsureWirelessB87Locked(h, err)) return false;
    std::array<uint8_t, kLedConfigLen> cfg{};
    if (wired) {
        if (!WiredReadValidatedLed(h, cfg)) {
            _cachedWiredPath.clear();
            _hasCachedWiredIdentity = false;
            err = "读取有线配置失败";
            return false;
        }
    } else {
        std::vector<uint8_t> raw;
        if (!ReadBlockLocked(h, kCmdReadLed, raw, kLedConfigLen) || !ValidateLedConfig(raw, true)) {
            err = "键盘休眠或读取校验失败";
            return false;
        }
        std::copy(raw.begin(), raw.end(), cfg.begin());
    }
    if (IsEpochCancelled(epoch, cancel)) return false;

    const auto original = cfg;
    const size_t palLen = wired ? kWiredPaletteLen : kPaletteLen;
    std::array<uint8_t, kWiredPaletteLen> palette{};
    bool palChanged = false;
    if (light) {
        const int reqEff = ParseModeToEffectId(light->mode);
        const int hwBri = (light->enabled && reqEff != 0) ? PercentToHwBrightness(light->brightness) : 0;
        const int targetEff = (reqEff == 0)
                                  ? (IsEffectSupported(static_cast<int>(original[10])) ? static_cast<int>(original[10]) : 1)
                                  : (IsEffectSupported(reqEff) ? reqEff : 1);
        const bool needPalette = hwBri > 0 && !IsSpectrumEffect(targetEff);
        const bool cached = _hasCachedPal && _cachedPalLen == palLen;
        if (needPalette && !cached && !ReadPaletteLocked(sess)) {
            err = "读取键盘调色板失败";
            return false;
        }
        auto patch = [&]() {
            cfg = original;
            if (_hasCachedPal) palette = _cachedPal;
            const auto& c = light->rgb;
            return PatchLedAndPalette(cfg, std::span(palette).first(palLen), light->enabled, light->mode,
                                      c[0], c[1], c[2], light->brightness, light->speed, palChanged);
        };
        if (!patch()) {
            err = "灯效配置校验失败";
            return false;
        }
        // The cache can avoid a palette read for existing colours. Always read
        // the live block before changing it, including wired metadata 483..511.
        if (palChanged && cached && (!ReadPaletteLocked(sess) || !patch())) {
            err = "调色板回读失败";
            return false;
        }
        if (IsEpochCancelled(epoch, cancel)) return false;
    }
    if (settings) {
        cfg[3] = static_cast<uint8_t>(std::clamp(settings->debounce, 1, 8) - 1);
        cfg[15] = settings->winLocked ? 1u : 0u;
        cfg[24] = static_cast<uint8_t>(std::clamp(settings->sleepMinutes, 0, 20) * 2);
        cfg[26] = settings->knobLighting ? 1u : 0u;
    }
    if (IsEpochCancelled(epoch, cancel)) return false;
    if (!palChanged && cfg == original) {
        BuildAndStoreSnapshot(wired, original);
        return true;
    }
    if (!PrepareWriteLocked(cancel, epoch)) return false;
    if (!wired) {
        if (!WaitKeysQuietCancellable(1200, cancel, epoch)) {
            if (!IsEpochCancelled(epoch, cancel)) err = "请松开按键后重试";
            return false;
        }
    }
    if (IsEpochCancelled(epoch, cancel)) return false;
    // From the first nonvolatile packet onward, finish the transaction even
    // if the next selection is already queued.
    if (palChanged && !WritePaletteLocked(sess, std::span(palette).first(palLen), err)) {
        NoteWriteLocked(wired);
        return false;
    }
    const auto expected = cfg;
    auto matches = [&](const auto& actual) {
        if (settings && (actual[3] != expected[3] || actual[15] != expected[15] ||
                         actual[24] != expected[24] || actual[26] != expected[26])) return false;
        if (!light) return true;
        const size_t off = 56u + size_t(expected[10]) * 2u;
        return actual[10] == expected[10] && actual[off] == expected[off] && actual[off + 1] == expected[off + 1];
    };
    if (wired) {
        ULONGLONG writeTick = 0;
        if (!WiredWriteAndVerifyLed(h, cfg, "写入键盘配置失败", "有线配置回读校验失败", err, matches, &writeTick)) {
            NoteWriteLocked(true);
            return false;
        }
        _lastWriteTick = writeTick;
    } else {
        if (!palChanged) Sleep(25);
        // Every 0x04 packet is already verified by firmware ACK + checksum in WriteBlockLocked.
        // Never blast 0x44 back into the SH68F90's ~600ms flash-commit blackout window.
        const bool acked = WriteBlockLocked(h, kCmdSetLed, cfg, err);
        NoteWriteLocked(false);
        if (!acked) return false;
    }
    BuildAndStoreSnapshot(wired, cfg);
    return true;
}

bool ByKeyboardClient::FlashLowBatteryAlert() {
    // Best-effort transient red pulse on the number row when the mouse battery drops low.
    ScopedKeyboardMutex guard(0);
    if (!guard) return false;
    ApplyPendingPanelSyncLocked();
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

    const uint32_t startEpoch = CurrentEpoch();
    if (_lastWriteTick || FullscreenForeground() || IsAnyKeyDownNow()) return false;

    constexpr int kHalfSteps = 7;
    constexpr ULONGLONG kStepMs = 48;
    for (int pulse = 0; pulse < 2; ++pulse) {
        const auto pulseStart = GetTickCount64();
        for (int step = 1; step <= kHalfSteps * 2; ++step) {
            if (CurrentEpoch() != startEpoch || IsAnyKeyDownNow()) {
                SaveSharedCacheLocked(sess.isWired);
                return false;
            }
            const double p = double(std::min(step, 2 * kHalfSteps - step)) / kHalfSteps;
            const auto r = static_cast<uint8_t>(std::lround(0xFF * p));
            const auto gb = static_cast<uint8_t>(std::lround(0x16 * p));
            bool ok = false;
            if (sess.isWired) {
                const auto req = BuildWiredRamNumberRowFrame(r, gb, gb);
                ok = hid::SetFeature(sess.handle.Get(), req.data(), req.size());
            } else {
                const auto pkt = BuildRamNumberRowPacket(r, gb, gb);
                ok = hid::WriteReport(sess.handle.Get(), pkt.data(), pkt.size(), 150);
            }
            _lastRamTxTick = GetTickCount64();
            if (!ok) {
                SaveSharedCacheLocked(sess.isWired);
                return false;
            }
            const auto next = pulseStart + step * kStepMs;
            const auto now = GetTickCount64();
            if (now < next) Sleep(static_cast<DWORD>(next - now));
        }
        if (!pulse) Sleep(70);
    }
    SaveSharedCacheLocked(sess.isWired);
    return true;
}

} // namespace checore
