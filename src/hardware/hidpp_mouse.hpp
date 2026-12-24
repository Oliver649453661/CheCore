#pragma once

#include "core/types.hpp"
#include "hardware/native_hid.hpp"
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace checore {

class HidppClient {
public:
    MouseSnapshot ReadSnapshot(bool forceRescan = false);
    bool SetDpi(int dpi, std::string& error);
    bool SetReportRateHz(int hz, std::string& error);
    bool SetOnboardMode(bool onboard, std::string& error);
    bool SetCurrentOnboardSlot(int slot, std::string& error);
    bool WriteOnboardSlot1(const int dpiLevels[5], int defaultDpiIndex, int reportRateHz,
                           bool enableOnboardMode, std::string& error);

    static MouseIdentity DecodeIdentity(uint8_t version, std::span<const uint8_t> payload);
    static uint16_t Crc16Ccitt(const uint8_t* data, size_t len);

private:
    static constexpr uint8_t REPORT_LONG = 0x11;
    static constexpr uint8_t SW_ID = 0x0B;

    static constexpr uint16_t FEAT_DEVICE_INFO = 0x0003;
    static constexpr uint16_t FEAT_DEVICE_NAME = 0x0005;
    static constexpr uint16_t FEAT_BATTERY_STATUS = 0x1000;
    static constexpr uint16_t FEAT_BATTERY_VOLTAGE = 0x1001;
    static constexpr uint16_t FEAT_UNIFIED_BATTERY = 0x1004;
    static constexpr uint16_t FEAT_ADJUSTABLE_DPI = 0x2201;
    static constexpr uint16_t FEAT_REPORT_RATE = 0x8060;
    static constexpr uint16_t FEAT_ONBOARD_PROFILES = 0x8100;

    std::mutex _sync;
    std::wstring _cachedPath;
    UniqueHandle _cachedHandle;
    bool _batchVerified = false;
    int _batchFailures = 0;
    uint16_t _cachedPid = 0;
    uint8_t _cachedDevIdx = 0;
    std::map<uint16_t, uint8_t> _featureMap;
    MouseIdentity _cachedIdentity;
    std::string _cachedName;
    std::string _cachedProtoVer;

    // Static per-device capability & Slot-1 flash cache (eliminates ~22 redundant RF packets per poll!)
    bool _hasDpiRangeCache = false;
    int _cachedMinDpi = 100, _cachedMaxDpi = 25600, _cachedDpiStep = 50;
    bool _hasRatesCache = false;
    std::vector<int> _cachedSupportedRates;
    bool _hasOnboardDescCache = false;
    uint8_t _cachedObFmt = 0;
    int _cachedObCount = 0, _cachedObSectorSize = 0;
    bool _hasSlot1Cache = false;
    int _cachedSlot1Dpis[5] = { 0, 0, 0, 0, 0 };
    int _cachedSlot1DefaultIdx = 0;
    int _cachedSlot1RateHz = 0;
    bool _cachedOnboardMode = false;
    bool _hasOnboardModeCache = false;
    bool _hasActiveSlotCache = false;
    int _cachedActiveSlot = 0;

    HANDLE EnsureConnectedLocked();
    void InvalidateConnectionLocked();
    uint8_t GetFeatureLocked(HANDLE h, uint16_t featureId);
    MouseIdentity ReadIdentityLocked(HANDLE h, uint8_t index);
    std::string ReadDeviceNameLocked(HANDLE h, uint8_t devIdx);
    bool ReadLiveBatchLocked(HANDLE h, uint8_t (&replies)[4][20]);
    bool ReadBatteryLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live);
    void ReadDpiLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live);
    void ReadReportRateLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live);
    void ReadOnboardInfoLocked(HANDLE h, MouseSnapshot& snap, const uint8_t* live);
    bool ReadSectorLocked(HANDLE h, uint8_t fOb, uint16_t sectorId, int sectorSize, std::vector<uint8_t>& out);
    bool TrySetOnboardDpiIndexForValueLocked(HANDLE h, int dpi);
    bool CommandLocked(HANDLE h, uint8_t devIdx, uint8_t featIdx, uint8_t fnId,
                       const uint8_t* args, size_t argLen, uint8_t resp[20], DWORD timeoutMs = 200,
                       bool* outTimedOut = nullptr);
};

} // namespace checore
