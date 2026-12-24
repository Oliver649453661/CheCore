#pragma once

#include "hardware/acpi_wmi.hpp"
#include "core/types.hpp"
#include <array>
#include <mutex>
#include <string>

namespace checore {

struct ChannelRegisterState {
    uint8_t pwmCtrl = 0;
    uint8_t offTemp = 0;
    uint8_t startTemp = 0;
    uint8_t fullTemp = 0;
    uint8_t startPwm = 0;
    uint8_t slopeCtl = 0;
    uint8_t delta = 0;
    uint8_t target = 0;
    uint8_t bank2SlopeDec = 0;
    uint8_t bank2EvZa = 0;
    uint8_t bank2EvZb = 0;
    uint8_t bank2EvZc = 0;
    uint8_t bank3EvZdi = 0;
};

class SuperIoFanController {
public:
    explicit SuperIoFanController(AcpiWmiBridge& wmi) : _wmi(wmi) {}

    static bool IsCriticalAutonomousOnlyChannel(int idx) {
        return idx == 0 || idx == 4 || idx == 5;
    }

    FanSystemSnapshot ReadSnapshot(bool forceRescan = false);
    bool ApplyProfile(const std::string& profileName, const FanChannelConfig customChannels[6], std::string& err);
    bool SetSingleChannelManual(int channelIndex, int percent, std::string& err);
    bool SetSingleChannelCurve(int channelIndex, int startTempC, int fullTempC, int startPercent, std::string& err);
    void RestoreSafeOnExit();

    struct ProfilePreset {
        int startTempC;
        int fullTempC;
        int startPercent;
        int deltaC;
    };
    static ProfilePreset GetRecommendedPreset(const std::string& profileLower, int channelIndex);
    static bool BootIdsMatch(const std::string& a, const std::string& b);

private:
    AcpiWmiBridge& _wmi;
    std::mutex _lock;

    bool _initialized = false;
    uint16_t _chipId = 0;
    uint16_t _idxPort = 0;
    uint16_t _datPort = 0;
    std::string _biosFwVer;
    std::string _bootSessionId;

    bool _hasTrustedBiosBaseline = false;
    std::array<ChannelRegisterState, 6> _biosBaseline{};
    bool _channelCacheValid = false;
    std::array<ChannelRegisterState, 6> _cachedChannels{};
    ULONGLONG _lastChannelSyncTick = 0;
    bool _everSeenSpinning[6] = { false, false, false, false, false, false };

    struct EcBankSession {
        SuperIoFanController& ctrl;
        uint8_t savedBankReg = 0;
        uint8_t curBank = 0xFF;
        bool active = false;
        bool Enter(std::string& err);
        bool Select(uint8_t bank, std::string& err);
        ~EcBankSession();
    };

    bool ReadSio(uint16_t regPort, uint16_t valPort, uint8_t reg, uint8_t& val, std::string& err);
    bool WriteSio(uint16_t regPort, uint16_t valPort, uint8_t reg, uint8_t val, std::string& err);
    bool ReadEc(uint8_t reg, uint8_t& val, std::string& err);
    bool WriteEc(uint8_t reg, uint8_t val, std::string& err);

    bool EnsureInitializedLocked(std::string& err);
    bool CaptureAllChannelsLocked(EcBankSession& bank, std::array<ChannelRegisterState, 6>& out, std::string& err);
    bool RestoreSingleChannelLocked(EcBankSession& bank, int idx, const ChannelRegisterState& st, std::string& err);
    bool DisableExtraVectorsLocked(EcBankSession& bank, int idx, std::string& err);
    bool WriteManualPercentLocked(EcBankSession& bank, int idx, int percent, std::string& err);
    bool WriteSmartGuardianCurveLocked(EcBankSession& bank, int idx, int startTempC, int fullTempC, int startPercent,
                                       int tempSource, int deltaC, std::string& err);
    std::string RollbackChannelsLocked(EcBankSession& bank, const std::array<ChannelRegisterState, 6>& snap, const std::vector<int>& indices);

    static bool HasAnyExtraVectorEnabled(const ChannelRegisterState& st);
    static bool TryLoadBootBaselineFast(const std::string& bootId, std::string& outFwVer,
                                        uint16_t& outChipId, uint16_t& outIdxPort, uint16_t& outDatPort,
                                        std::array<ChannelRegisterState, 6>& out);
    static bool TryLoadMatchingBootBaseline(const std::string& bootId, const std::string& fwVer,
                                            uint16_t chipId, uint16_t idxPort, uint16_t datPort,
                                            std::array<ChannelRegisterState, 6>& out);
    static bool IsBaselineFromDifferentBoot(const std::string& currentBootId);
    static bool TrySaveBootBaseline(const std::string& bootId, const std::string& fwVer,
                                    uint16_t chipId, uint16_t idxPort, uint16_t datPort,
                                    const std::array<ChannelRegisterState, 6>& channels);
};

} // namespace checore
