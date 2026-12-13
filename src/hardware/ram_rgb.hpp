#pragma once

#include "hardware/acpi_wmi.hpp"
#include "core/types.hpp"
#include "core/util.hpp"
#include <mutex>
#include <string>
#include <vector>

namespace checore {

class RamRgbController {
public:
    explicit RamRgbController(AcpiWmiBridge& wmi) : _wmi(wmi) {}

    RamRgbSnapshot Probe(bool forceRescan = false);
    bool ApplyAllDimms(const std::string& modeName, uint8_t r, uint8_t g, uint8_t b,
                       int brightnessPct, int speedLevel, std::string& err);
    JsonValue DiagnoseAndTestApply(const std::string& hexColor, int brightnessPct);

private:
    static constexpr uint8_t kTargetBus = 2;
    static constexpr uint16_t REG_DEVICE_NAME = 0x1000;
    static constexpr uint16_t REG_LED_COUNT = 0x1C02;
    static constexpr uint16_t REG_MODE = 0x8020;
    static constexpr uint16_t REG_EFFECT = 0x8021;
    static constexpr uint16_t REG_SPEED = 0x8022;
    static constexpr uint16_t REG_DIRECTION = 0x8023;
    static constexpr uint16_t REG_APPLY_V2 = 0x80A0;
    static constexpr uint16_t REG_COLORS_DIRECT_V2 = 0x8100;
    static constexpr uint16_t REG_COLORS_EFFECT_V2 = 0x8160;
    static constexpr int kMaxVerifiedV2Leds = 10;

    AcpiWmiBridge& _wmi;
    std::mutex _lock;
    bool _scanned = false;
    std::vector<RamDimmDevice> _cachedDimms;
    std::string _lastDebug;
    bool _hasLastApplied = false;
    uint8_t _lastEffect = 0xFF, _lastSpeed = 0xFF, _lastR = 0, _lastG = 0, _lastB = 0;

    std::vector<RamDimmDevice> ScanEneDimmsLocked();
    bool TryIdentifyVerifiedV2(uint8_t bus, uint8_t addr7, std::string& chipName, int& ledCount, uint8_t& usedReadCmd, std::string& dbg);
    bool GsaEneReadRegLocked(uint8_t bus, uint8_t addr7, uint16_t reg16, uint8_t readCmd, uint8_t& value);
    bool GsaEneWriteRegLocked(const RamDimmDevice& d, uint16_t reg16, uint8_t value, std::string& err);
    bool GsaEneWriteChunkedLocked(const RamDimmDevice& d, uint16_t baseReg, const uint8_t* buf, size_t len, std::string& err);
    bool ApplySingleDimm(const RamDimmDevice& d, uint8_t eneEffect, uint8_t eneSpeed,
                         uint8_t sr, uint8_t sg, uint8_t sb, std::string& failStage);
    JsonValue ReadRegsSnapshotLocked(const std::vector<RamDimmDevice>& dimms);

    static bool IsVerifiedV2Signature(const std::string& name);
    static uint16_t SwapBytes(uint16_t reg16) { return (uint16_t)(((reg16 & 0xFF) << 8) | ((reg16 >> 8) & 0xFF)); }
    static bool GuardAllowedEneWrite(const RamDimmDevice& d, uint16_t startReg, size_t len, std::string& err);
};

} // namespace checore
