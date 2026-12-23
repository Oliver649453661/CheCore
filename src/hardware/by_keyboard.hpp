#pragma once

#include "core/types.hpp"
#include "hardware/native_hid.hpp"
#include <array>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>

namespace checore {

// Native zero-driver HID client for BY Tech / SinoWealth keyboards
// (verified on ilovbee B87: wired 258A:0199 FF00:0001 Report 0x06 520B,
//  wireless 3554:FA09 FF02:0002 Report 0x13 20B, fingerprint 03-00-00-00-01-54).
// All non-volatile config/palette writes strictly use Read-Modify-Write with
// signature validation, transport isolation, and ACK / readback verification.
class ByKeyboardClient {
public:
    static constexpr uint16_t kWirelessVid = hid::kCompxVid;       // 0x3554
    static constexpr uint16_t kWirelessPid = 0xFA09;
    static constexpr uint16_t kWiredVid = hid::kSinoWealthVid;     // 0x258A
    static constexpr uint16_t kWiredPid = 0x0199;                  // ilovbee B87 wired
    static constexpr uint8_t kReportId = 0x13;
    static constexpr size_t kPacketLen = 20;
    static constexpr size_t kLedConfigLen = 128;
    static constexpr size_t kPaletteLen = 490;       // 2.4G wireless 0x49 / 0x09 (35 x 14B)
    static constexpr size_t kWiredPaletteLen = 512;  // USB wired 0x8A / 0x0A (full 512B block)
    static constexpr std::array<uint8_t, 6> kIlovbeeB87Model = {0x03, 0x00, 0x00, 0x00, 0x01, 0x54};
    // Firmware LedMask bits (bit ui-1 == 1 -> unsupported effect that turns LEDs off: 6, 9, 14, 18).
    static constexpr uint32_t kMaskedEffectBits = 0x22120u;

    // Pure protocol helpers (unit-tested offline without touching hardware).
    static uint8_t Checksum(std::span<const uint8_t> packet19);
    static std::array<uint8_t, kPacketLen> BuildPacket(uint8_t cmd, uint8_t total, uint8_t index, uint8_t sub,
                                                       std::span<const uint8_t> chunk);
    static KeyboardIdentity DecodeIdentityReply(std::span<const uint8_t> packet20);
    static KeyboardIdentity DecodeWiredIdentity(std::span<const uint8_t> psd6, std::span<const uint8_t> fwInfo = {});
    static bool ValidateLedConfig(std::span<const uint8_t> cfg, bool expectWireless);
    static bool ValidatePalette(std::span<const uint8_t> pal, bool expectWired = false);
    static bool DecodeLedConfig(std::span<const uint8_t> cfg, std::span<const uint8_t> pal, KeyboardSnapshot& out);
    static bool IsEffectSupported(int effectId);
    static int ParseModeToEffectId(const std::string& modeName);
    static std::string EffectIdToModeName(int effectId);
    static int PercentToHwBrightness(int percent);
    static int HwBrightnessToPercent(int hwBri);
    static int SpeedToHwSpeed(int speed1to5);
    static bool PatchLedAndPalette(std::array<uint8_t, kLedConfigLen>& cfg, std::span<uint8_t> pal,
                                   bool enabled, const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                                   int brightnessPercent, int speed1to5, bool& paletteChanged);

    static bool IsWiredDevicePresent();
    KeyboardSnapshot ReadSnapshot(bool forceRescan = false, bool respectUserIdle = false);
    bool LastKnownSnapshot(KeyboardSnapshot& out) const;
    bool ApplyLighting(bool enabled, const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                       int brightnessPercent, int speed1to5, std::string& err);
    bool ApplySettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, std::string& err);

private:
    struct HidSession {
        UniqueHandle handle;
        std::wstring path;
        bool isWired = false;
    };

    bool AcquireWiredSession(bool forceRescan, HidSession& out);
    bool AcquireWirelessSession(bool forceRescan, HidSession& out);
    bool AcquireSession(bool forceRescan, HidSession& out, bool& receiverFound);
    bool EnsureWirelessB87Locked(HANDLE h, std::string& err);
    void SyncTransportCache(bool isWired);
    void StoreLastSnapshot(const KeyboardSnapshot& snap);
    KeyboardSnapshot BuildAndStoreSnapshot(bool isWired, std::span<const uint8_t> cfg);
    bool QueryIdentityLocked(HANDLE h, KeyboardIdentity& out);
    bool QueryLinkOnlineLocked(HANDLE h, bool& online);
    bool ReadBlockLocked(HANDLE h, uint8_t readCmd, std::vector<uint8_t>& out, size_t expectedLen,
                         int maxAttempts = 2);
    bool WriteBlockLocked(HANDLE h, uint8_t writeCmd, std::span<const uint8_t> payload, std::string& err);
    bool ReadBluetoothBattery(KeyboardSnapshot& out);
    static void WaitKeysQuiet(DWORD maxWaitMs);
    static bool IsUserIdleBeyond(DWORD thresholdMs);

    std::wstring _cachedWiredPath;
    KeyboardIdentity _cachedWiredIdentity;
    bool _hasCachedWiredIdentity = false;

    std::wstring _cachedWirelessPath;
    KeyboardIdentity _cachedWirelessIdentity;
    bool _hasCachedWirelessIdentity = false;

    mutable std::mutex _cacheLock;
    KeyboardSnapshot _lastSnapshot;
    bool _hasLastSnapshot = false;

    bool _cachedTransportWired = false;
    std::array<uint8_t, kWiredPaletteLen> _cachedPal{};
    size_t _cachedPalLen = 0;
    bool _hasCachedPal = false;
};

} // namespace checore
