#pragma once

#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace checore {

enum class ChargingState : int32_t {
    Unknown = -1,
    Discharging = 0,
    Recharging = 1,
    AlmostFull = 2,
    Full = 3,
    SlowCharging = 4
};

enum class RgbEffectMode : uint8_t {
    Off = 0,
    Static = 1,
    Pulse = 2,
    Flash = 3,
    ColorCycle = 4,
    Meteor = 5,
    Wave = 6,
    DoubleFlash = 51
};

// A receiver PID identifies the USB adapter. Only the mouse's own
// deviceInformation reply can select a product-specific illustration.
enum class MouseFamily : uint8_t { Unknown = 0, ProXSuperlight };
enum class ShellFinish : uint8_t { Unknown = 0, Black, White, Magenta, Red };

struct MouseIdentity {
    MouseFamily family = MouseFamily::Unknown;
    uint8_t extension = 0xff; // Unknown if deviceInformation predates v2.

    constexpr bool operator==(const MouseIdentity&) const = default;

    constexpr ShellFinish Finish() const {
        if (family != MouseFamily::ProXSuperlight) return ShellFinish::Unknown;
        switch (extension) {
        case 0:
            return ShellFinish::Black;
        case 1:
            return ShellFinish::White;
        case 2:
            return ShellFinish::Magenta;
        case 3:
            return ShellFinish::Red;
        default:
            return ShellFinish::Unknown;
        }
    }
};

struct MouseSnapshot {
    bool connected = false;
    std::string deviceName = "未检测到罗技鼠标";
    uint16_t productId = 0;
    uint8_t deviceIndex = 0;
    MouseIdentity identity;
    bool isWired = false;
    std::string protocolVersion;

    bool hasBattery = false;
    int batteryPercent = 0;
    ChargingState chargingState = ChargingState::Unknown;
    bool IsCharging() const {
        return chargingState == ChargingState::Recharging || chargingState == ChargingState::AlmostFull ||
               chargingState == ChargingState::SlowCharging;
    }

    bool hasDpi = false;
    int currentDpi = 0;
    int defaultDpi = 0;
    int minDpi = 100;
    int maxDpi = 25600;
    int dpiStep = 50;

    bool hasReportRate = false;
    int currentReportRateHz = 0;
    std::vector<int> supportedReportRatesHz;

    bool hasOnboardProfiles = false;
    bool isOnboardMode = false;
    int currentProfileSlot = 0;
    int onboardProfileCount = 0;
    int onboardSectorSize = 0;
    uint8_t onboardProfileFormat = 0;
    bool hasSlot1Data = false;
    int onboardSlot1Dpis[5] = { 0, 0, 0, 0, 0 };
    int onboardSlot1DefaultIndex = 0;
    int onboardSlot1ReportRateHz = 0;
    int onboardCurrentDpiIndex = -1;

    std::string lastError;
};

struct It5702Info {
    bool connected = false;
    std::wstring devicePath;
    std::string productString;
    std::string firmwareVersion;
    std::string chipIdHex;
    uint16_t productId = 0;
    uint8_t stripDetectMask = 0;
    std::string error;
};

struct FanChannelSnapshot {
    int index = 0;
    std::string name;
    int rpm = 0;
    bool isAuto = true;
    bool hasExtraVectors = false;
    bool manualAllowed = false;
    int tempSourceIndex = 0;
    int sourceTempC = 0;
    int effectivePercent = 0;
    int startTempC = 25;
    int fullTempC = 72;
    int startPercent = 30;
    bool isPresent = false;
};

struct FanSystemSnapshot {
    bool connected = false;
    bool hasTrustedBiosBaseline = false;
    std::string chipName;
    std::string ecPorts;
    int cpuTempC = 0;
    int systemTempC = 0;
    int vrmTempC = 0;
    int pchTempC = 0;
    int allTempsC[6] = { 0, 0, 0, 0, 0, 0 };
    std::vector<FanChannelSnapshot> channels;
    std::string error;
};

struct RamDimmDevice {
    std::string transport;
    uint8_t gsaBus = 2;
    uint8_t addr7 = 0;
    std::string chipName;
    int ledCount = 8;
    uint8_t readCmd = 0x81;
};

struct RamRgbSnapshot {
    bool available = false;
    std::vector<RamDimmDevice> dimms;
    std::string summary;
    std::string debugNote;
    std::string error;
};

struct SystemSnapshot {
    bool isAdmin = false;
    MouseSnapshot mouse;
    It5702Info motherboardRgb;
    FanSystemSnapshot fans;
    RamRgbSnapshot ramRgb;
};

struct FanChannelConfig {
    int index = 0;
    std::string name;
    bool overrideEnabled = false;
    bool customManual = false;
    int manualPercent = 50;
    int startTempC = 25;
    int fullTempC = 72;
    int startPercent = 30;
};

struct AppConfig {
    std::string theme = "auto"; // "auto" | "light" | "dark"
    int pollIntervalSeconds = 3;
    int mousePollIntervalSeconds = 45;
    bool applyOnStartup = true;

    int dpiPresets[5] = { 1200, 1800, 3000, 4000, 4800 };
    int defaultDpiIndex = 4;
    int preferredReportRateHz = 1000;
    int lowBatteryThreshold = 20;

    bool lightsEnabled = true;
    bool syncRamWithMotherboard = true;

    std::string mbMode = "Static";
    std::string mbColorHex = "#DCEEFF";
    int mbBrightness = 85;
    int mbSpeed = 4;

    bool ramEnabled = true;
    std::string ramMode = "Static";
    std::string ramColorHex = "#FFFFFF";
    int ramBrightness = 85;
    int ramSpeed = 3;

    std::string fanProfile = "Bios";
    FanChannelConfig customChannels[6];

    AppConfig();
    void Normalize();
    // Zero brightness is an off state. Explicitly turning lights back on must
    // select a visible level even if a previous CLI call stored mode "Off".
    void SetLightsEnabled(bool enabled, int restoreBrightness = 5);
    bool ResolveIsDarkTheme() const;
    bool Save(std::string& err);
    static AppConfig Load();
    static bool TryParseFanProfile(const std::string& input, std::string& canonical);
    static std::string NormalizeHex(const std::string& hex, const std::string& fallback);
    static void ParseHexRgb(const std::string& hex, uint8_t& r, uint8_t& g, uint8_t& b);
};

struct LightingRequest {
    bool lightsEnabled = true;
    bool syncRamWithMotherboard = true;
    bool saveMotherboardFlash = false;
    std::string mbMode = "Static";
    std::string mbColorHex = "#DCEEFF";
    int mbBrightness = 85;
    int mbSpeed = 4;
    bool ramEnabled = true;
    std::string ramMode = "Static";
    std::string ramColorHex = "#FFFFFF";
    int ramBrightness = 85;
    int ramSpeed = 3;

    static LightingRequest FromConfig(const AppConfig& cfg, bool saveFlash) {
        LightingRequest r;
        r.lightsEnabled = cfg.lightsEnabled;
        r.syncRamWithMotherboard = cfg.syncRamWithMotherboard;
        r.saveMotherboardFlash = saveFlash;
        r.mbMode = cfg.mbMode;
        r.mbColorHex = cfg.mbColorHex;
        r.mbBrightness = cfg.mbBrightness;
        r.mbSpeed = cfg.mbSpeed;
        r.ramEnabled = cfg.ramEnabled;
        r.ramMode = cfg.ramMode;
        r.ramColorHex = cfg.ramColorHex;
        r.ramBrightness = cfg.ramBrightness;
        r.ramSpeed = cfg.ramSpeed;
        return r;
    }
};

struct LightingApplyResult {
    bool mbOk = false;
    bool mbFlashSaved = false;
    std::string mbError;
    bool ramAttempted = false;
    bool ramOk = false;
    std::string ramError;

    bool AllSucceeded() const { return mbOk && (!ramAttempted || ramOk); }

    std::string BuildStatusSummary(const std::string& okLabel) const {
        if (AllSucceeded()) {
            if (!ramAttempted) return okLabel + "（仅主板）";
            return mbFlashSaved ? "已写入主板闪存 ✓" : okLabel;
        }
        if (mbOk && ramAttempted && !ramOk)
            return "主板已应用 · " + (ramError.empty() ? std::string("内存失败") : ramError);
        if (!mbOk && ramAttempted && ramOk)
            return "内存已应用 · 主板: " + (mbError.empty() ? std::string("失败") : mbError);
        return (mbError.empty() ? std::string("主板失败") : mbError) +
               (ramAttempted && !ramError.empty() ? (" / " + ramError) : std::string());
    }
};

// Fixed-size POD shared-memory struct (Local\CheCore_Snapshot_Shm) for <20ms instant panel hydration
#pragma pack(push, 4)
struct SharedFanRow {
    int32_t rpm;
    int32_t effectivePercent;
    int32_t startTempC;
    int32_t fullTempC;
    int32_t startPercent;
    uint8_t isAuto;
    uint8_t hasExtraVectors;
    uint8_t manualAllowed;
    uint8_t isPresent;
};

struct SharedSnapshotShm {
    uint32_t magic;        // 0x43484331 ('CHC1')
    uint32_t version;      // 1
    volatile LONG seq;     // seqlock counter (odd = writing, even = stable)
    uint32_t daemonPid;
    uint64_t daemonHwnd;
    uint64_t panelHwnd;
    uint64_t lastPanelClosedTick;

    // Mouse
    uint8_t mouseConnected;
    uint8_t mouseIsWired;
    uint8_t mouseHasBattery;
    uint8_t mouseHasDpi;
    uint8_t mouseHasReportRate;
    uint8_t mouseHasOnboard;
    uint8_t mouseIsOnboardMode;
    uint8_t mouseOnboardFmt;
    int32_t mouseBatteryPct;
    int32_t mouseChargingState;
    int32_t mouseCurrentDpi;
    int32_t mouseReportRateHz;
    uint8_t mouseRateMask; // bit0=125, bit1=250, bit2=500, bit3=1000
    uint8_t mouseHasSlot1;
    // Occupy the two previously unused padding bytes in the CHC1 layout.
    uint8_t mouseFamily;
    uint8_t mouseExtension;
    int32_t mouseSlot1Dpis[5];
    int32_t mouseSlot1DefaultIdx;
    int32_t mouseSlot1RateHz;
    char mouseName[64];
    char mouseProto[16];

    // Motherboard & Fans & RAM
    uint8_t isAdmin;
    uint8_t mbRgbConnected;
    uint8_t fansConnected;
    uint8_t fansHasBaseline;
    uint8_t ramAvailable;
    uint8_t ramDimmCount;
    uint8_t fanManualOverrideActive; // signals daemon to run --restore-safe on exit/shutdown
    uint8_t autoStartState;          // 0=unknown, 1=disabled, 2=enabled (eliminates schtasks spawn on panel open)
    int32_t cpuTempC;
    int32_t sysTempC;
    int32_t vrmTempC;
    int32_t pchTempC;
    SharedFanRow fans[6];
    char ramSummary[96];
    char mbChipName[48];
};
#pragma pack(pop)
static_assert(sizeof(SharedSnapshotShm) == 488);
static_assert(offsetof(SharedSnapshotShm, mouseSlot1Dpis) == 68);
static_assert(offsetof(SharedSnapshotShm, isAdmin) == 176);

constexpr uint32_t kShmMagic = 0x43484331u;
constexpr uint32_t kShmVersion = 1u;
constexpr wchar_t kShmName[] = L"Local\\CheCore_Snapshot_Shm";
constexpr wchar_t kSingleInstanceMutex[] = L"Local\\CheCore_SingleInstance_Mutex";
constexpr wchar_t kShowFlyoutEvent[] = L"Local\\CheCore_ShowFlyout_Event";
constexpr UINT WM_APP_TRAY = WM_APP + 10;
constexpr UINT WM_APP_SYNC_FROM_PANEL = WM_APP + 11;
constexpr UINT WM_APP_CLOSE_PANEL = WM_APP + 12;
constexpr UINT WM_APP_EXIT_DAEMON = WM_APP + 13;
constexpr UINT WM_APP_RESTART_ELEVATED = WM_APP + 14;
constexpr UINT WM_APP_MOUSE_POLL_DONE = WM_APP + 15;
constexpr UINT WM_APP_RELOAD_LIGHTING = WM_APP + 16;

} // namespace checore
