#pragma once

#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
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
enum class KeyboardFamily : uint8_t { Unknown = 0, IlovbeeB87 };
enum class KeyboardFinish : uint8_t { Unknown = 0, BeeForest };

struct KeyboardIdentity {
    KeyboardFamily family = KeyboardFamily::Unknown;
    KeyboardFinish finish = KeyboardFinish::Unknown;
    uint8_t modelCode[6] = { 0, 0, 0, 0, 0, 0 };
    std::string firmwareVersion;

    bool operator==(const KeyboardIdentity& o) const {
        if (family != o.family || finish != o.finish || firmwareVersion != o.firmwareVersion) return false;
        for (int i = 0; i < 6; ++i)
            if (modelCode[i] != o.modelCode[i]) return false;
        return true;
    }
};

struct KeyboardSnapshot {
    bool connected = false;
    bool receiverPresent = false;
    bool asleep = false;
    bool isWired = false;
    bool isBluetooth = false;
    std::string deviceName = "未检测到兼容键盘";
    uint16_t vendorId = 0;
    uint16_t productId = 0;
    KeyboardIdentity identity;

    bool hasBattery = false;
    int batteryPercent = 0;
    ChargingState chargingState = ChargingState::Unknown;
    bool IsCharging() const {
        return chargingState == ChargingState::Recharging || chargingState == ChargingState::AlmostFull ||
               chargingState == ChargingState::SlowCharging;
    }

    bool hasLighting = false;
    int effectId = 1;
    int brightness = 4;  // hardware 0..4 (0 = off)
    int speed = 4;       // hardware 0..4
    int colorSlot = 0;   // 0..6 palette slot, 7 = multicolor
    std::string activeColorHex = "#DCEEFF";

    bool hasSettings = false;
    bool winKeyLocked = false;
    int sleepMinutes = 5;        // 0 = never, 1..20 min
    bool knobLightingMode = false; // false = media/volume, true = lighting
    int osMode = 0;              // 0 = Windows, 1 = Android, 2 = Mac
    int debounceLevel = 4;       // 1..8 (cfg[3] + 1; 1=fastest, 4=default, 8=strongest)

    std::string lastError;
};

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
    KeyboardSnapshot keyboard;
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

    bool syncKbWithMotherboard = true;
    bool kbEnabled = true;
    std::string kbMode = "Static";
    std::string kbColorHex = "#DCEEFF";
    int kbBrightness = 100;
    int kbSpeed = 4;

    std::string fanProfile = "Bios";
    FanChannelConfig customChannels[6];
    bool loadFailed = false;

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
    bool saveKeyboardFlash = false; // keyboard page only, independent of the board Save button
    std::string mbMode = "Static";
    std::string mbColorHex = "#DCEEFF";
    int mbBrightness = 85;
    int mbSpeed = 4;
    bool ramEnabled = true;
    std::string ramMode = "Static";
    std::string ramColorHex = "#FFFFFF";
    int ramBrightness = 85;
    int ramSpeed = 3;
    bool syncKbWithMotherboard = true;
    bool kbEnabled = true;
    std::string kbMode = "Static";
    std::string kbColorHex = "#DCEEFF";
    int kbBrightness = 100;
    int kbSpeed = 4;
    bool touchMb = true;
    bool touchRam = true;
    bool touchKb = true;

    static LightingRequest FromConfig(const AppConfig& cfg, bool saveFlash, bool mb = true, bool ram = true,
                                      bool kb = true) {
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
        r.syncKbWithMotherboard = cfg.syncKbWithMotherboard;
        r.kbEnabled = cfg.kbEnabled;
        r.kbMode = cfg.kbMode;
        r.kbColorHex = cfg.kbColorHex;
        r.kbBrightness = cfg.kbBrightness;
        r.kbSpeed = cfg.kbSpeed;
        r.touchMb = mb;
        r.touchRam = ram;
        r.touchKb = kb;
        return r;
    }
};

struct LightingApplyResult {
    bool mbAttempted = false;
    bool mbOk = false;
    bool mbFlashSaved = false;
    std::string mbError;
    bool ramAttempted = false;
    bool ramOk = false;
    std::string ramError;
    bool kbAttempted = false;
    bool kbOk = false;
    std::string kbError;

    bool AllSucceeded() const {
        return (!mbAttempted || mbOk) && (!ramAttempted || ramOk) && (!kbAttempted || kbOk);
    }

    std::string BuildStatusSummary(const std::string& okLabel) const {
        if (!mbAttempted && !ramAttempted && kbAttempted)
            return kbOk ? okLabel : (kbError.empty() ? std::string("键盘灯光失败") : kbError);
        if (!mbAttempted && ramAttempted && !kbAttempted)
            return ramOk ? okLabel : (ramError.empty() ? std::string("内存灯光失败") : ramError);
        if (AllSucceeded()) {
            if (mbAttempted && !ramAttempted && !kbAttempted) return okLabel + "（仅主板）";
            return mbFlashSaved ? "已写入主板闪存 ✓" : okLabel;
        }
        if ((!mbAttempted || mbOk) && (!ramAttempted || ramOk) && kbAttempted && !kbOk)
            return okLabel + " · 键盘: " + (kbError.empty() ? std::string("休眠或离线") : kbError);
        if (mbAttempted && mbOk && ramAttempted && !ramOk && (!kbAttempted || kbOk))
            return "主板已应用 · " + (ramError.empty() ? std::string("内存失败") : ramError);
        if (mbAttempted && !mbOk && ramAttempted && ramOk && (!kbAttempted || kbOk))
            return "内存已应用 · 主板: " + (mbError.empty() ? std::string("失败") : mbError);
        std::string parts;
        auto appendErr = [&](const std::string& msg) {
            if (!parts.empty()) parts += " / ";
            parts += msg;
        };
        if (mbAttempted && !mbOk) appendErr(mbError.empty() ? "主板失败" : mbError);
        if (ramAttempted && !ramOk) appendErr(ramError.empty() ? "内存失败" : ramError);
        if (kbAttempted && !kbOk) appendErr(kbError.empty() ? "键盘休眠或离线" : kbError);
        return parts.empty() ? okLabel : parts;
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
    uint32_t version;      // 3 (kShmVersion)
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

    // Keyboard (v3)
    uint8_t kbConnected;
    uint8_t kbReceiverPresent;
    uint8_t kbAsleep;
    uint8_t kbIsWired;
    uint8_t kbIsBluetooth;
    uint8_t kbHasBattery;
    uint8_t kbHasLighting;
    uint8_t kbHasSettings;
    uint8_t kbFamily;
    uint8_t kbFinish;
    uint8_t kbWinKeyLocked;
    uint8_t kbKnobLightingMode;
    int32_t kbBatteryPct;
    int32_t kbChargingState;
    int32_t kbEffectId;
    int32_t kbBrightness;
    int32_t kbSpeed;
    int32_t kbColorSlot;
    int32_t kbSleepMinutes;
    int32_t kbOsMode;
    int32_t kbDebounceLevel;
    char kbName[64];
    char kbColorHex[12];
    char kbFwVer[16];
};
#pragma pack(pop)
static_assert(sizeof(SharedSnapshotShm) == 628);
static_assert(std::is_trivially_copyable_v<SharedSnapshotShm>);
static_assert(offsetof(SharedSnapshotShm, seq) % 4 == 0);
static_assert(offsetof(SharedSnapshotShm, mouseSlot1Dpis) == 68);
static_assert(offsetof(SharedSnapshotShm, isAdmin) == 176);
static_assert(offsetof(SharedSnapshotShm, kbConnected) == 488);

constexpr uint32_t kShmMagic = 0x43484331u;
constexpr uint32_t kShmVersion = 3u;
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
constexpr UINT WM_APP_COMMIT_KB_LIGHT = WM_APP + 17;
constexpr UINT WM_APP_KB_LIVE = WM_APP + 18; // bounded RGB/effect data only, never a write request

} // namespace checore
