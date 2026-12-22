#pragma once

#include "core/types.hpp"
#include "hardware/native_hid.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace checore {

// Native zero-driver HID client for BY Tech / CompX 2.4G wireless keyboards
// (verified on ilovbee B87: 3554:FA09 FF02:0002 Report 0x13, model 03-00-00-00-01-54).
// All non-volatile config/palette writes strictly use Read-Modify-Write with
// 5A A5 signature validation, wireless flag preservation, and per-packet ACK checks.
class ByKeyboardClient {
public:
    static constexpr uint16_t kWirelessVid = hid::kCompxVid;       // 0x3554
    static constexpr uint16_t kWirelessPid = 0xFA09;
    static constexpr uint16_t kWiredVid = hid::kSinoWealthVid;     // 0x258A
    static constexpr uint16_t kWiredPid = 0x0199;                  // ilovbee B87 wired
    static constexpr uint8_t kReportId = 0x13;
    static constexpr size_t kPacketLen = 20;
    static constexpr size_t kLedConfigLen = 128;
    static constexpr size_t kPaletteLen = 490;
    static constexpr std::array<uint8_t, 6> kIlovbeeB87Model = {0x03, 0x00, 0x00, 0x00, 0x01, 0x54};

    // Pure protocol helpers (unit-tested offline without touching hardware).
    static uint8_t Checksum(std::span<const uint8_t> packet19);
    static std::array<uint8_t, kPacketLen> BuildPacket(uint8_t cmd, uint8_t total, uint8_t index, uint8_t sub,
                                                       std::span<const uint8_t> chunk);
    static KeyboardIdentity DecodeIdentityReply(std::span<const uint8_t> packet20);
    static bool ValidateLedConfig(std::span<const uint8_t> cfg, bool expectWireless);
    static bool ValidatePalette(std::span<const uint8_t> pal);
    static bool DecodeLedConfig(std::span<const uint8_t> cfg, std::span<const uint8_t> pal, KeyboardSnapshot& out);
    static int ParseModeToEffectId(const std::string& modeName);
    static std::string EffectIdToModeName(int effectId);
    static int PercentToHwBrightness(int percent);
    static int HwBrightnessToPercent(int hwBri);
    static int SpeedToHwSpeed(int speed1to5);
    static bool PatchLedAndPalette(std::array<uint8_t, kLedConfigLen>& cfg, std::array<uint8_t, kPaletteLen>& pal,
                                   bool enabled, const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                                   int brightnessPercent, int speed1to5, bool& paletteChanged);

    KeyboardSnapshot ReadSnapshot(bool forceRescan = false, bool respectUserIdle = false);
    bool ApplyLighting(bool enabled, const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                       int brightnessPercent, int speed1to5, std::string& err);
    bool ApplySettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, std::string& err);

private:
    struct HidSession {
        UniqueHandle handle;
        std::wstring path;
        bool isWired = false;
    };

    bool AcquireSession(bool forceRescan, HidSession& out, bool& receiverFound);
    bool QueryIdentityLocked(HANDLE h, KeyboardIdentity& out);
    bool QueryLinkOnlineLocked(HANDLE h, bool& online);
    bool ReadBlockLocked(HANDLE h, uint8_t readCmd, std::vector<uint8_t>& out, size_t expectedLen,
                         int maxAttempts = 2);
    bool WriteBlockLocked(HANDLE h, uint8_t writeCmd, std::span<const uint8_t> payload, std::string& err);
    bool ReadBluetoothBattery(KeyboardSnapshot& out);
    static void WaitKeysQuiet(DWORD maxWaitMs);
    static bool IsUserIdleBeyond(DWORD thresholdMs);

    std::wstring _cachedPath;
    KeyboardIdentity _cachedIdentity;
    bool _hasCachedIdentity = false;
    KeyboardSnapshot _lastSnapshot;
    bool _hasLastSnapshot = false;
    std::array<uint8_t, kLedConfigLen> _cachedCfg{};
    bool _hasCachedCfg = false;
    std::array<uint8_t, kPaletteLen> _cachedPal{};
    bool _hasCachedPal = false;
};

} // namespace checore
