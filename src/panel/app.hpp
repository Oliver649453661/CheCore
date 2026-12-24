#pragma once

#include "hardware/hardware_hub.hpp"
#include "hardware/platform_info.hpp"
#include "panel/layout.hpp"
#include "core/types.hpp"
#include "core/theme.hpp"
#include "core/util.hpp"
#include <windows.h>
#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <vector>

struct ID2D1Factory;
struct ID2D1RenderTarget;
struct ID2D1DCRenderTarget;
struct ID2D1SolidColorBrush;
struct ID2D1LinearGradientBrush;
struct ID2D1RadialGradientBrush;
struct ID2D1StrokeStyle;
struct IDWriteFactory;
struct IDWriteTextFormat;
struct IDWriteTextLayout;
struct IWICImagingFactory;
struct IWICBitmap;

namespace checore {
namespace d2d_icons {
struct IconGeometryCache;
}

class D2dPanelApp {
public:
    D2dPanelApp(int anchorX, int anchorY, bool demo = false);
    ~D2dPanelApp();

    // Runs interactive layered Direct2D flyout until dismissed; returns exit code
    int RunInteractive();

    // Renders offscreen HiDPI PNG preview (identical pipeline to live window!)
    static bool RenderPreviewToPng(const std::wstring& pngPath, const std::string& forceTheme, bool expandedDrawers,
                                   double dpi = 144.0, panel::Page page = panel::Page::Mouse, bool offline = false,
                                   const std::string& color = {});
    static bool SelfTest(std::string& report);

    // Prints microsecond-precision UI frame & memory benchmark to stdout
    static std::string RunUiBenchmark(double dpi = 144.0);

private:
    enum ControlId : int {
        CID_NONE = 0,
        CID_PAGE_MOUSE,
        CID_PAGE_KEYBOARD,
        CID_PAGE_COOLING,
        CID_PAGE_LIGHTING,
        CID_STATUS,
        CID_LIGHT_CONFIRM,
        CID_LIGHT_CANCEL,
        CID_RAM_BRI_SLIDER,
        CID_LIGHT_MASTER_TOGGLE,
        CID_LIGHT_SAVE_FLASH,
        CID_LIGHT_MODE_0,
        CID_LIGHT_MODE_1,
        CID_LIGHT_MODE_2,
        CID_LIGHT_MODE_3,
        CID_LIGHT_MODE_4,
        CID_LIGHT_SWATCH_0,
        CID_LIGHT_SWATCH_1,
        CID_LIGHT_SWATCH_2,
        CID_LIGHT_SWATCH_3,
        CID_LIGHT_SWATCH_4,
        CID_LIGHT_SWATCH_5,
        CID_LIGHT_SWATCH_6,
        CID_LIGHT_SWATCH_7,
        CID_LIGHT_HEX_INPUT,
        CID_LIGHT_HEX_APPLY,
        CID_LIGHT_BRI_SLIDER,
        CID_LIGHT_SPD_SLIDER,
        CID_RAM_SYNC_BTN,
        CID_RAM_ENABLE_TOGGLE,
        CID_RAM_SWATCH_0,
        CID_RAM_SWATCH_1,
        CID_RAM_SWATCH_2,
        CID_RAM_SWATCH_3,
        CID_RAM_SWATCH_4,
        CID_RAM_SWATCH_5,
        CID_RAM_SWATCH_6,
        CID_RAM_SWATCH_7,
        CID_LIGHT_KB_SYNC_BTN,
        CID_LIGHT_KB_ENABLE_TOGGLE,
        CID_LIGHT_KB_SWATCH_0,
        CID_LIGHT_KB_SWATCH_1,
        CID_LIGHT_KB_SWATCH_2,
        CID_LIGHT_KB_SWATCH_3,
        CID_LIGHT_KB_SWATCH_4,
        CID_LIGHT_KB_SWATCH_5,
        CID_LIGHT_KB_SWATCH_6,
        CID_LIGHT_KB_SWATCH_7,
        CID_LIGHT_KB_BRI_SLIDER,
        CID_KB_SAVE_FLASH,
        CID_KB_SYNC_BTN,
        CID_KB_ENABLE_TOGGLE,
        CID_KB_MODE_0,
        CID_KB_MODE_1,
        CID_KB_MODE_2,
        CID_KB_MODE_3,
        CID_KB_MODE_4,
        CID_KB_SWATCH_0,
        CID_KB_SWATCH_1,
        CID_KB_SWATCH_2,
        CID_KB_SWATCH_3,
        CID_KB_SWATCH_4,
        CID_KB_SWATCH_5,
        CID_KB_SWATCH_6,
        CID_KB_SWATCH_7,
        CID_KB_BRI_SLIDER,
        CID_KB_SPD_SLIDER,
        CID_KB_SLEEP_0,
        CID_KB_SLEEP_1,
        CID_KB_SLEEP_2,
        CID_KB_SLEEP_3,
        CID_KB_SLEEP_4,
        CID_KB_KNOB_MEDIA,
        CID_KB_KNOB_LIGHT,
        CID_KB_WINLOCK_TOGGLE,
        CID_KB_DEBOUNCE_0,
        CID_KB_DEBOUNCE_1,
        CID_KB_DEBOUNCE_2,
        CID_ADMIN_ELEVATE,
        CID_FAN_ALL_TOGGLE,
        CID_FAN_PROFILE_0,
        CID_FAN_PROFILE_1,
        CID_FAN_PROFILE_2,
        CID_FAN_PROFILE_3,
        CID_FAN_PROFILE_4,
        CID_FAN_TILE_0,
        CID_FAN_TILE_1,
        CID_FAN_TILE_2,
        CID_FAN_TILE_3,
        CID_FAN_TILE_4,
        CID_FAN_TILE_5,
        CID_FAN_DRAWER_AUTO,
        CID_FAN_DRAWER_MANUAL,
        CID_FAN_DRAWER_CLOSE,
        CID_FAN_MANUAL_SLIDER,
        CID_FAN_CURVE_START_PCT,
        CID_FAN_CURVE_START_TEMP,
        CID_FAN_CURVE_FULL_TEMP,
        CID_RATE_0,
        CID_RATE_1,
        CID_RATE_2,
        CID_RATE_3,
        CID_ONBOARD_MODE,
        CID_HOST_MODE,
        CID_FLASH_SLOT1,
        CID_CONFIRM_NO,
        CID_CONFIRM_YES,
        CID_DPI_SLIDER,
        CID_DPI_FINETUNE_TOGGLE,
        CID_DPI_PRESET_0,
        CID_DPI_PRESET_1,
        CID_DPI_PRESET_2,
        CID_DPI_PRESET_3,
        CID_DPI_PRESET_4,
        CID_DPI_CUSTOM_INPUT,
        CID_DPI_CUSTOM_APPLY,
        CID_DPI_CUSTOM_SAVE,
        CID_AUTOSTART_TOGGLE,
        CID_REFRESH_BTN,
        CID_THEME_BTN,
        CID_EXIT_BTN,
        CID_COUNT
    };

    struct HitRect {
        ControlId id = CID_NONE;
        float x = 0, y = 0, w = 0, h = 0;
        bool enabled = true;
        bool inScrollArea = true;
        std::wstring_view tooltip;
    };

    struct Painter;
    using Page = panel::Page;

    struct Spring {
        float x = 0.0f;
        float v = 0.0f;
        bool initialized = false;
        bool Step(float target, float omega, float zeta, float dt);
        void Snap(float value) {
            x = value;
            v = 0.0f;
            initialized = true;
        }
    };

    struct SegmentSelection {
        float Position(int selectedSlot, float dt, bool animate, bool& activeOut, float& stretchOut,
                       float& landGlowOut, uint32_t frameSeq);

        int targetSlot = -1;
        Spring pos;
        float landGlow = 0.0f;
        uint32_t lastStepSeq = 0;
    };

    struct ToggleAnim {
        void Step(bool on, bool pressed, float dt, bool animate, bool& activeOut, uint32_t frameSeq);

        Spring pos;
        Spring lens;
        uint32_t lastStepSeq = 0;
    };

    struct BrushCache {
        ID2D1LinearGradientBrush* hero = nullptr;
        ID2D1LinearGradientBrush* ceramic = nullptr;
        ShellFinish finish = ShellFinish::Unknown;
        ID2D1LinearGradientBrush* mouseBody = nullptr;
        ID2D1LinearGradientBrush* mouseKeys = nullptr;
        ID2D1LinearGradientBrush* spectrum = nullptr;
        ID2D1RadialGradientBrush* glow = nullptr;
        void ReleaseTheme();
        void Release();
    };

    // Cached Win32 cursors (zero LoadCursorW churn on WM_SETCURSOR)
    HCURSOR _curArrow = nullptr;
    HCURSOR _curHand = nullptr;
    HCURSOR _curIbeam = nullptr;

    int _anchorX = 0;
    int _anchorY = 0;
    bool _offscreenMode = false;
    bool _demo = false;
    Page _page = Page::Mouse;
    panel::Layout _layout{};
    ControlId _keyFocus = CID_NONE;
    bool _confirmLightVisible = false;
    bool _refreshMouse = false, _refreshKeyboard = false, _refreshBoard = false;
    bool _replaceInput = false;
    int _wheelRemainder = 0;

    PlatformInfo _platform;
    AppConfig _config;
    SystemSnapshot _snap;
    SnapshotShmClient _shm;
    HardwareHub _hub;

    bool _isDark = true;
    theme::Palette _palette{};
    bool _autoStartChecked = false;
    bool _autoStartBusy = false;
    bool _showAllFans = false;
    bool _fanDrawerOpen = false;
    std::string _pendingFanProfile;
    int _selectedFanIndex = 0;
    bool _dpiFineTuneOpen = false;
    bool _confirmFlashVisible = false;
    int _selectedPresetSlot = 4;
    int _pendingDpi = 4800;

    // Live interactive slider drag state
    ControlId _draggingSlider = CID_NONE;
    float _dragTrackX = 0;
    float _dragTrackW = 0;
    int _dpiBeforeDrag = 4800;
    int _lastLitBrightness = 5;
    int _liveBri = 85;
    int _liveRamBri = 85;
    int _liveSpd = 4;
    int _liveKbBri = 100;
    int _liveKbSpd = 4;
    int _liveFanManual = 50;
    int _liveCurveStartPct = 30;
    int _liveCurveStartTemp = 25;
    int _liveCurveFullTemp = 72;

    // In-canvas themed text input state (#HEX and Custom DPI)
    ControlId _focusedInput = CID_NONE;
    std::string _hexEditText;
    std::string _dpiEditText;
    bool _caretVisible = true;

    // Footer status message
    std::wstring _footerStatus;
    int _footerTone = 0; // 0=muted, 1=accent, 2=amber, 3=crimson

    // Hover / Press / Tooltip / Scroll
    ControlId _hoverId = CID_NONE;
    ControlId _pressedId = CID_NONE;
    bool _tooltipShown = false;
    bool _trackingMouse = false;
    std::vector<HitRect> _hits;
    float _scrollOffset = 0.0f;
    // Only allocated when a short window first scrolls past the device drawing.
    std::vector<uint32_t> _heroPixels;
    std::array<int, CID_COUNT> _hitIndex{};
    ControlId _reveal = CID_NONE;

    // Animation (damped springs ported from liquid-glass physics)
    ULONGLONG _openedTick = 0;
    ULONGLONG _lastFrameTick = 0;
    ULONGLONG _lastKbWakeKickTick = 0;
    bool _closing = false;
    bool _closeRequestedByExit = false;
    bool _closeRequestedByElevate = false;
    bool _animateSelection = true;
    bool _selectionAnimating = false;
    RECT _selectionArea{};
    bool _paintQueued = false;
    SegmentSelection _pageIndicator, _lightModeLens, _fanProfileLens, _reportRateLens, _mouseModeLens,
        _dpiPresetLens, _kbModeLens, _kbSleepLens, _kbKnobLens, _kbDebounceLens;
    ToggleAnim _lightToggleAnim, _ramToggleAnim, _kbToggleAnim, _lightKbToggleAnim, _kbWinLockAnim,
        _autoStartToggleAnim;
    ControlId _sliderAnimId = CID_NONE;
    Spring _sliderLensSpring;

    // Geometry & DPI
    HWND _hwnd = nullptr;
    bool _useDwmAcrylic = false;
    float _dpi = 144.0f;
    RECT _workAreaPx = {};
    int _lastWinLeft = -99999;
    int _lastWinTop = -99999;
    int _lastWinW = 0;
    int _lastWinH = 0;

    // Dynamic Direct2D / DirectWrite / WIC resources (loaded ONLY in panel/preview!)
    bool _comOwned = false;
    ID2D1Factory* _d2dFactory = nullptr;
    IDWriteFactory* _dwriteFactory = nullptr;
    IWICImagingFactory* _wicFactory = nullptr;
    ID2D1StrokeStyle* _roundStroke = nullptr;

    IDWriteTextFormat* _tfHeading = nullptr;
    IDWriteTextFormat* _tfBrand = nullptr;
    IDWriteTextFormat* _tfTitle = nullptr;
    IDWriteTextFormat* _tfBody = nullptr;
    IDWriteTextFormat* _tfSmall = nullptr;
    IDWriteTextFormat* _tfMicro = nullptr;
    IDWriteTextFormat* _tfMonoLg = nullptr;
    IDWriteTextFormat* _tfMonoMd = nullptr;
    IDWriteTextFormat* _tfMonoSm = nullptr;
    IDWriteTextFormat* _tfMonoXs = nullptr;

    struct TextLayoutEntry {
        uint64_t hash = 0;
        IDWriteTextFormat* tf = nullptr;
        std::wstring text;
        int wQ = 0;
        int hQ = 0;
        int align = 0;
        IDWriteTextLayout* layout = nullptr;
        uint32_t lastUse = 0;
    };

    struct MonoDigitFontCache {
        IDWriteTextFormat* tf = nullptr;
        IDWriteTextLayout* glyphs[16] = {}; // '0'..'9', '%', '°', '-', '~', 'C', 'L'
        float advance = 0.0f;
        float glyphH = 0.0f;
        bool ready = false;
        void Release();
    };

    struct CaretPixelBackup {
        bool valid = false;
        bool drawn = false;
        RECT pxRect{};
        std::vector<uint32_t> saved;
    };

    ID2D1DCRenderTarget* _dcRt = nullptr;
    ID2D1RenderTarget* _rt = nullptr;
    ID2D1SolidColorBrush* _br = nullptr;
    BrushCache _brushes;
    d2d_icons::IconGeometryCache* _iconCache = nullptr;
    std::vector<TextLayoutEntry> _textCache;
    std::array<int16_t, 256> _textBuckets{};
    uint32_t _textCacheGen = 0;
    MonoDigitFontCache _monoCache[4];
    CaretPixelBackup _caretBackup;
    HDC _dibDc = nullptr;
    HBITMAP _dibBmp = nullptr;
    void* _dibBits = nullptr;
    HDC _tileDc = nullptr;
    HBITMAP _tileBmp = nullptr;
    void* _tileBits = nullptr;
    int _tilePxW = 0;
    int _tilePxH = 0;
    bool _tileBound = false;
    uint32_t _paintSeq = 0;
    bool _frameValid = false;
    int _surfPxW = 0;
    int _surfPxH = 0;

    // Dual serialized hardware workers with lean Win32 thread stacks (128 KB MB / 64 KB Mouse)
    UniqueHandle _stopWorkersEvent;
    std::mutex _mbQMutex;
    std::queue<std::function<void()>> _mbQ;
    std::optional<AppConfig> _pendingConfig;
    UniqueHandle _mbQSignal;
    struct KbRamPreviewReq {
        b87::Scene scene{};
        uint64_t gen = 0;
    };
    bool _hasCoalescedLight = false;
    LightingRequest _coalescedLightReq;
    std::string _coalescedLightLabel;
    uint64_t _coalescedLightGen = 0;
    uint64_t _coalescedKbGen = 0;
    bool _hasCoalescedKbPreview = false;
    KbRamPreviewReq _coalescedKbPreview{};
    ULONGLONG _kbCommitDue = 0;
    bool _kbCommitPending = false;
    bool _kbSaving = false;
    std::string _kbCommitLabel;
    std::atomic<uint64_t> _lightWriteGen{0};
    std::atomic<uint64_t> _kbLightGen{0};
    std::atomic<bool> _mbRefreshPending{false};
    std::atomic<bool> _mbForceRescan{false};
    std::atomic<uint64_t> _mbWriteGen{0};
    UniqueHandle _mbWorker;

    std::mutex _mouseQMutex;
    struct MouseAction {
        std::function<void(uint64_t)> run;
        uint64_t gen;
        bool dpi;
    };
    std::queue<MouseAction> _mouseQ;
    UniqueHandle _mouseQSignal;
    std::atomic<bool> _mouseRefreshPending{false};
    std::atomic<bool> _mouseForceRescan{false};
    std::atomic<uint64_t> _mouseWriteGen{0};
    std::atomic<bool> _kbRefreshPending{false};
    std::atomic<bool> _kbWiredCheckPending{false};
    std::atomic<bool> _kbForceRescan{false};
    std::atomic<uint64_t> _kbWriteGen{0};
    std::atomic<uint64_t> _kbSettingGen{0};
    UniqueHandle _mouseWorker;

    static DWORD WINAPI MbWorkerThunk(LPVOID param);
    static DWORD WINAPI MouseWorkerThunk(LPVOID param);

    std::mutex _uiSyncLock;
    std::queue<std::function<void()>> _uiCallbacks;

    // Initialization & Teardown
    bool InitGraphics();
    bool EnsureWicFactory();
    void ShutdownGraphics();
    void HibernateGraphics();
    void ReleaseRenderTargetOnly();
    void ClearTextLayoutCache();
    void ReleaseSurface();
    bool EnsureSurface(int pxW, int pxH);
    bool EnsureRenderTarget();
    IDWriteTextLayout* GetCachedTextLayout(std::wstring_view txt, IDWriteTextFormat* tf, float w, float h,
                                           int align);
    bool TryDrawMonoNumber(std::wstring_view txt, IDWriteTextFormat* tf, float x, float y, float w, float h,
                           int align);
    bool ToggleCaretDirectPixels(bool presentToWindow);
    void RestoreCaretPixels(bool discard = true);
    bool StartWorkers();
    void StopAndDrainWorkers();
    void MbWorkerLoop();
    void MouseWorkerLoop();

    void PostUi(std::function<void()> fn);
    void DrainUiCallbacks();
    void PopulateSample(bool offline = false);
    void RefreshFinished(int group); // 0=board, 1=mouse, 2=keyboard
    void SetStatus(const std::string& utf8Msg, int tone);
    void NotifyDaemonSync(bool configChanged = false);
    void ReloadLighting();
    void AcceptSavedLighting(const AppConfig& saved, uint64_t generation);

    // Layout & Rendering
    const theme::Palette& GetPalette() const { return _palette; }
    void EnsureBrushCache();
    bool ApplyDwmBackdrop();
    panel::Layout Measure() const;
    float FanDrawerY() const;
    bool FanManual() const;
    float PageHeight() const;
    const HitRect* Hit(ControlId id) const;
    void SelectPage(Page page);
    void Reveal(ControlId id);
    void RepaintViewport(float from = 0.0f, float to = 10000.0f);
    void RepaintFooter();
    bool GetControlPixelRect(ControlId id, float padDip, RECT& outRect) const;
    bool LayoutAndPaint(bool pushToWindow, const RECT* dirtyPixels = nullptr, bool isAnimTick = false);
    void PresentWindow(const RECT* dirtyPixels);
    void RequestPaint();
    void PaintControls(ControlId first, ControlId second = CID_NONE);
    void PaintControlRow(ControlId id, float extraTopDip = 4.0f, float extraBotDip = 4.0f);
    bool TryFastScroll(float oldScroll, float newScroll, bool presentToWindow);
    void ClosePanel(bool lostFocus = false);

    // Input handling
    static LRESULT CALLBACK WndProcThunk(HWND hw, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleMessage(HWND hw, UINT msg, WPARAM wp, LPARAM lp);
    ControlId HitTest(float dipX, float dipY, HitRect* outRect = nullptr) const;
    void HandleClick(ControlId id);
    bool UpdateSliderFromMouse(float dipX, bool commit);
    static bool IsSlider(ControlId id);
    void SetMasterLighting(bool on);
    void SelectBoardColor(const std::string& hex);
    void DetachKeyboardFromSync();
    void FocusInput(ControlId id);
    void CancelDrag();
    void MoveKeyboardFocus(int delta);
    void HandleKeyDown(WPARAM vk);
    void HandleChar(wchar_t ch);

    // Hardware dispatches
    void QueueConfigSave();
    void SaveKeyboardLighting();
    void SendLighting(const LightingRequest& request, const std::string& label, uint64_t gen, uint64_t kbGen);
    void DispatchLighting(bool saveFlash, const std::string& okLabel, bool touchMb = true, bool touchRam = true,
                          bool touchKb = true, bool commitKb = false);
    bool CanKbLivePreview() const;
    void QueueKbRamPreview(const b87::Scene& scene);
    void PreviewKbBrightness(int percent);
    void FlushPendingKbCommit();
    void HandOffKbCommitToDaemon();
    void ApplyKeyboardSettings(int sleepMinutes, bool knobLightingMode, bool winKeyLocked, int debounceLevel,
                               const std::string& label);
    void DispatchFanProfile(const std::string& profId, const std::string& label);
    void QueueFanChange(const std::string& profile, const std::string& label,
                        std::optional<FanChannelConfig> channel);
    void CommitSingleFanManual();
    void CommitSingleFanCurve();
    void SetSelectedFanMode(bool manual);
    void ApplyTypedHex();
    int FindDpiPresetSlot(int dpi) const;
    void QueueMouseWrite(std::function<void(uint64_t)> fn, bool dpi = false, bool isMouseWrite = true);
    void FinishMouseWrite(uint64_t gen, bool ok, const std::string& status);
    void ApplyDpi(int dpi);
    void ApplyTypedDpi();
    void ApplyReportRate(int hz);
    void ApplyOnboardMode(bool onboard);
    void ExecuteFlashSlot1();
    void SyncLiveSlidersFromState();
};

} // namespace checore
