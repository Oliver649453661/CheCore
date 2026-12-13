#pragma once

#include "core/types.hpp"
#include "hardware/native_hid.hpp"
#include <mutex>
#include <string>

namespace checore {

class It5702RgbController {
public:
    static constexpr uint16_t kIteVid = 0x048D;
    static constexpr uint16_t kTargetUsagePage = 0xFF89;
    static constexpr uint16_t kTargetUsage = 0x00CC;
    static constexpr uint8_t kReportId = 0xCC;
    static constexpr size_t kReportLen = 64;
    static constexpr int kZoneCount = 8;

    It5702Info Probe();
    bool SetAllZones(RgbEffectMode mode, uint8_t r, uint8_t g, uint8_t b,
                     int brightnessPct, int speedLevel, bool saveToFlash,
                     bool& flashSaved, std::string& err);

    static RgbEffectMode ParseModeName(const std::string& name);
    static std::string MapMbModeToRamMode(const std::string& mbMode);

private:
    std::mutex _ioLock;
    std::wstring _cachedPath;
    UniqueHandle _cachedHandle;
    uint16_t _cachedPid = 0;
    bool _identityVerified = false;
    bool _hasLastApplied = false;
    uint8_t _lastHwMode = 0, _lastBri = 0;
    uint32_t _lastColor = 0;
    uint16_t _lastT0 = 0, _lastT1 = 0, _lastT2 = 0;

    void InvalidateCacheLocked();
    HANDLE EnsureHandleLocked(std::string& err);
    bool QueryFirmwareLocked(HANDLE h, uint8_t resp[64], std::string& err);
    static bool SetFeatureRetry(HANDLE h, const uint8_t pkt[64]);
};

} // namespace checore
