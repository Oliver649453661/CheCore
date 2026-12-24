#include "panel/app.hpp"
#include "panel/state.hpp"
#include <d2d1.h>
#include <psapi.h>
#include <cmath>
#include <cstdio>

namespace checore {
using namespace panel;

// Shared deterministic fixture. Previews and benchmarks never load user files,
// open shared memory, probe a device or capture a BIOS baseline.
void D2dPanelApp::PopulateSample(bool offline) {
    _platform = {true, "Ryzen 7 7700", 2, 16, true};
    _config.fanProfile = "Standard";
    _config.mbColorHex = "#A855F7";
    _config.mbMode = "Static";
    _config.mbBrightness = 10;
    _config.ramColorHex = "#38BDF8";
    _config.ramBrightness = 55;
    _config.kbColorHex = "#38BDF8";
    _config.kbBrightness = 100;
    _config.kbSpeed = 4;
    _hexEditText = _config.mbColorHex;
    _snap = {};
    _footerStatus.clear();
    _footerTone = 0;
    if (offline) return;
    _snap.motherboardRgb.connected = true;
    {
        _snap.keyboard.connected = true;
        _snap.keyboard.receiverPresent = true;
        _snap.keyboard.deviceName = "ilovbee B87";
        _snap.keyboard.vendorId = 0x3554;
        _snap.keyboard.productId = 0xFA09;
        _snap.keyboard.identity.family = KeyboardFamily::IlovbeeB87;
        _snap.keyboard.identity.finish = KeyboardFinish::BeeForest;
        _snap.keyboard.identity.firmwareVersion = "1.0";
        _snap.keyboard.hasLighting = true;
        _snap.keyboard.effectId = 12;
        _snap.keyboard.brightness = 4;
        _snap.keyboard.speed = 4;
        _snap.keyboard.colorSlot = 5;
        _snap.keyboard.activeColorHex = "#38BDF8";
        _snap.keyboard.hasSettings = true;
        _snap.keyboard.winKeyLocked = false;
        _snap.keyboard.sleepMinutes = 5;
        _snap.keyboard.knobLightingMode = false;
        _snap.keyboard.osMode = 0;
        _snap.keyboard.debounceLevel = 4;
    }
    {
        _snap.mouse.connected = true;
        _snap.mouse.identity = {MouseFamily::ProXSuperlight, 3};
        _snap.mouse.deviceName = "PRO X SUPERLIGHT";
        _snap.mouse.isWired = false;
        _snap.mouse.protocolVersion = "4.2";
        _snap.mouse.hasBattery = true;
        _snap.mouse.batteryPercent = 84;
        _snap.mouse.chargingState = ChargingState::Discharging;
        _snap.mouse.hasDpi = true;
        _snap.mouse.currentDpi = 4800;
        _snap.mouse.hasReportRate = true;
        _snap.mouse.currentReportRateHz = 1000;
        _snap.mouse.supportedReportRatesHz = {125, 250, 500, 1000};
        _snap.mouse.hasOnboardProfiles = true;
        _snap.mouse.isOnboardMode = true;
        _snap.mouse.onboardProfileFormat = 0x04;
        _snap.mouse.hasSlot1Data = true;
        int d[5] = {1200, 1800, 3000, 4000, 4800};
        for (int i = 0; i < 5; i++) _snap.mouse.onboardSlot1Dpis[i] = d[i];
        _snap.mouse.onboardSlot1DefaultIndex = 4;
        _snap.mouse.onboardSlot1ReportRateHz = 1000;
    }
    {
        _snap.isAdmin = true;
        _snap.fans.connected = true;
        _snap.fans.hasTrustedBiosBaseline = true;
        _snap.fans.chipName = "ITE IT8689E";
        _snap.fans.cpuTempC = 52;
        _snap.fans.systemTempC = 35;
        _snap.fans.vrmTempC = 44;
        _snap.fans.pchTempC = 40;
        const struct {
            int idx;
            const char* nm;
            int rpm;
            bool ev;
            bool man;
            int pct;
            bool pres;
        } rows[6] = {{0, "CPU", 1480, true, false, 50, true},     {1, "System 1", 610, false, true, 36, true},
                     {2, "System 2", 0, false, true, 25, false},  {3, "System 3", 635, false, true, 37, true},
                     {4, "CPU OPT", 1890, true, false, 54, true}, {5, "Pump", 0, false, false, 30, false}};
        _snap.fans.channels.clear();
        for (auto& r : rows) {
            FanChannelSnapshot c;
            c.index = r.idx;
            c.name = r.nm;
            c.rpm = r.rpm;
            c.isAuto = true;
            c.hasExtraVectors = r.ev;
            c.manualAllowed = r.man;
            c.effectivePercent = r.pct;
            c.startTempC = 25;
            c.fullTempC = 72;
            c.startPercent = 30;
            c.isPresent = r.pres;
            _snap.fans.channels.push_back(c);
        }
    }
    {
        _snap.ramRgb.available = true;
        _snap.ramRgb.summary = "2×DDR5 · ENE";
        _snap.ramRgb.dimms.resize(2);
    }
}

std::string D2dPanelApp::RunUiBenchmark(double dpi) {
    D2dPanelApp app(0, 0, true);
    app._offscreenMode = true;
    app._dpi = (float)dpi;
    app.PopulateSample();
    app.SyncLiveSlidersFromState();

    LARGE_INTEGER freq = {};
    QueryPerformanceFrequency(&freq);
    auto nowUs = [&]() {
        LARGE_INTEGER t = {};
        QueryPerformanceCounter(&t);
        return (double)t.QuadPart * 1e6 / (double)freq.QuadPart;
    };

    auto getMemKb = [](double& ws, double& priv) {
        PROCESS_MEMORY_COUNTERS_EX pmc = {};
        pmc.cb = sizeof(pmc);
        GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc));
        ws = pmc.WorkingSetSize / 1024.0;
        priv = pmc.PrivateUsage / 1024.0;
    };

    double ws0, p0, ws1, p1, ws2, p2, ws3, p3, ws4, p4;
    getMemKb(ws0, p0);

    double t0 = nowUs();
    if (!app.InitGraphics()) return "BENCH_INIT_FAILED\r\n";
    double initGfxMs = (nowUs() - t0) / 1000.0;
    getMemKb(ws1, p1);

    double t1 = nowUs();
    if (!app.LayoutAndPaint(false)) return "BENCH_PAINT_FAILED\r\n";
    double firstPaintMs = (nowUs() - t1) / 1000.0;
    double coldMs = (nowUs() - t0) / 1000.0;
    getMemKb(ws2, p2);

    double wsA, pA, wsB, pB, wsC, pC, wsD, pD;
    getMemKb(wsA, pA); // right after FirstPaint

    // Verify permanently bound tile writes fresh pixels without any re-BindDC
    app._rt->BeginDraw();
    app._rt->SetTransform(D2D1::Matrix3x2F::Identity());
    app._rt->PushAxisAlignedClip(D2D1::RectF(0, 0, 16, 24), D2D1_ANTIALIAS_MODE_ALIASED);
    app._rt->Clear(D2D1::ColorF(1.0f, 0.0f, 0.0f, 1.0f));
    app._rt->PopAxisAlignedClip();
    app._rt->EndDraw();
    uint32_t pxA = static_cast<uint32_t*>(app._tileBits)[5 * app._tilePxW + 5];
    app._rt->BeginDraw();
    app._rt->SetTransform(D2D1::Matrix3x2F::Identity());
    app._rt->PushAxisAlignedClip(D2D1::RectF(0, 0, 16, 24), D2D1_ANTIALIAS_MODE_ALIASED);
    app._rt->Clear(D2D1::ColorF(0.0f, 1.0f, 0.0f, 1.0f));
    app._rt->PopAxisAlignedClip();
    app._rt->EndDraw();
    uint32_t pxB = static_cast<uint32_t*>(app._tileBits)[5 * app._tilePxW + 5];

    // 0. Measure bare zero-rebind tile floor (16x24 clip on permanently bound tile)
    t0 = nowUs();
    for (int i = 0; i < 500; ++i) {
        app._rt->BeginDraw();
        app._rt->PushAxisAlignedClip(D2D1::RectF(0, 0, 16, 24), D2D1_ANTIALIAS_MODE_ALIASED);
        app._rt->Clear(D2D1::ColorF(0.04f, 0.04f, 0.05f, 1.0f));
        app._rt->PopAxisAlignedClip();
        app._rt->EndDraw();
    }
    if (pxA != 0xFFFF0000 || pxB != 0xFF00FF00) return "BENCH_BIND_FAILED\r\n";
    double bareFloorUs = (nowUs() - t0) / 500.0;

    // 1. Offscreen Full frame redraw (100 frames)
    app.LayoutAndPaint(false, nullptr); // warm bind
    t0 = nowUs();
    for (int i = 0; i < 100; ++i) {
        app._pendingDpi = 1200 + (i % 50) * 100;
        if (!app.LayoutAndPaint(false, nullptr)) return "BENCH_FRAME_FAILED\r\n";
    }
    double fullOffUs = (nowUs() - t0) / 100.0;

    // DWM layout rendered to memory. These timings exclude window presentation.
    app._offscreenMode = false;
    app._useDwmAcrylic = true;
    app.LayoutAndPaint(false, nullptr); // allocate liveDwm surface & hits
    t0 = nowUs();
    for (int i = 0; i < 100; ++i) {
        app._pendingDpi = 1200 + (i % 50) * 100;
        if (!app.LayoutAndPaint(false, nullptr)) return "BENCH_FRAME_FAILED\r\n";
    }
    double fullLiveUs = (nowUs() - t0) / 100.0;
    getMemKb(wsB, pB);

    // 2a. Brightness single-row slider drag dirty-rect (500 frames)
    auto visit = [&](Page page) {
        app._focusedInput = app._draggingSlider = app._sliderAnimId = CID_NONE;
        app._page = page;
        app._scrollOffset = 0;
        return app.LayoutAndPaint(false);
    };
    if (!visit(Page::Lighting) || !app.Hit(CID_LIGHT_BRI_SLIDER)) return "BENCH_BRIGHTNESS_FAILED\r\n";
    RECT briDirty{};
    const float sc = app._dpi / 96.0f;
    for (const auto& hr : app._hits) {
        if (hr.id == CID_LIGHT_BRI_SLIDER) {
            briDirty = {(LONG)std::floor((hr.x - 12.0f) * sc), (LONG)std::floor((hr.y - 6.0f) * sc),
                        (LONG)std::ceil((hr.x + hr.w + 60.0f) * sc), (LONG)std::ceil((hr.y + hr.h + 6.0f) * sc)};
            break;
        }
    }
    app._draggingSlider = CID_LIGHT_BRI_SLIDER;
    app._sliderAnimId = CID_LIGHT_BRI_SLIDER;
    app._sliderLensSpring.Snap(1.0f);
    t0 = nowUs();
    for (int i = 0; i < 500; ++i) {
        app._liveBri = 10 + (i % 90);
        if (!app.LayoutAndPaint(false, &briDirty)) return "BENCH_PARTIAL_FAILED\r\n";
    }
    double briSliderUs = (nowUs() - t0) / 500.0;

    // 2b. DPI slider + header readout dirty-rect (500 frames)
    if (!visit(Page::Mouse) || !app.Hit(CID_DPI_SLIDER) || !app.Hit(CID_RATE_0)) return "BENCH_MOUSE_FAILED\r\n";
    RECT sliderDirty{};
    for (const auto& hr : app._hits) {
        if (hr.id == CID_DPI_SLIDER) {
            sliderDirty = {(LONG)std::floor((hr.x - 16.0f) * sc), (LONG)std::floor((hr.y - 42.0f) * sc),
                           (LONG)std::ceil((hr.x + hr.w + 16.0f) * sc), (LONG)std::ceil((hr.y + hr.h + 8.0f) * sc)};
            break;
        }
    }
    app._draggingSlider = CID_DPI_SLIDER;
    app._sliderAnimId = CID_DPI_SLIDER;
    app._sliderLensSpring.Snap(1.0f);
    t0 = nowUs();
    for (int i = 0; i < 500; ++i) {
        app._pendingDpi = 800 + (i % 80) * 50;
        if (!app.LayoutAndPaint(false, &sliderDirty)) return "BENCH_PARTIAL_FAILED\r\n";
    }
    double sliderDirtyUs = (nowUs() - t0) / 500.0;
    app._draggingSlider = CID_NONE;
    app._sliderAnimId = CID_NONE;

    // 3. Segmented report rate control (500 frames)
    RECT segDirty{};
    for (const auto& hr : app._hits) {
        if (hr.id == CID_RATE_0) {
            segDirty = {(LONG)std::floor((hr.x - 10.0f) * sc), (LONG)std::floor((hr.y - 6.0f) * sc),
                        (LONG)std::ceil((hr.x + kContentW + 10.0f) * sc),
                        (LONG)std::ceil((hr.y + hr.h + 8.0f) * sc)};
            break;
        }
    }
    t0 = nowUs();
    for (int i = 0; i < 500; ++i) {
        app._snap.mouse.currentReportRateHz = kRateVals[i % 4];
        if (!app.LayoutAndPaint(false, &segDirty)) return "BENCH_PARTIAL_FAILED\r\n";
    }
    double segDirtyUs = (nowUs() - t0) / 500.0;

    // 3b. Hex typing dirty-rect (500 keystrokes)
    if (!visit(Page::Lighting) || !app.Hit(CID_LIGHT_HEX_INPUT)) return "BENCH_HEX_FAILED\r\n";
    RECT hexDirty{};
    for (const auto& hr : app._hits) {
        if (hr.id == CID_LIGHT_HEX_INPUT) {
            hexDirty = {(LONG)std::floor((hr.x - 6.0f) * sc), (LONG)std::floor((hr.y - 6.0f) * sc),
                        (LONG)std::ceil((hr.x + hr.w + 6.0f) * sc), (LONG)std::ceil((hr.y + hr.h + 6.0f) * sc)};
            break;
        }
    }
    app._focusedInput = CID_LIGHT_HEX_INPUT;
    static const char* kHexSamples[4] = {"#38BDF8", "#A855F7", "#22C55E", "#F59E0B"};
    t0 = nowUs();
    for (int i = 0; i < 500; ++i) {
        app._hexEditText = kHexSamples[i & 3];
        if (!app.LayoutAndPaint(false, &hexDirty)) return "BENCH_PARTIAL_FAILED\r\n";
    }
    double hexTypeUs = (nowUs() - t0) / 500.0;
    getMemKb(wsC, pC); // after Sliders+Seg+Hex

    // 3c. Fast pixel-blit scroll (200 scroll ticks — constrain work area so scroll is active)
    app._focusedInput = CID_NONE;
    app._workAreaPx = {0, 0, 1920, 760};
    app._scrollOffset = 0.0f;
    app.LayoutAndPaint(false, nullptr);
    double scrollFastUs = 0.0;
    {
        float maxScr = std::max(0.0f, app._layout.MaxScroll());
        if (maxScr > 60.0f) {
            t0 = nowUs();
            for (int i = 0; i < 200; ++i) {
                float target = (i & 1) ? 34.0f : 0.0f;
                if (!app.TryFastScroll(app._scrollOffset, target, false) ||
                    std::fabs(app._scrollOffset - target) > 0.5f)
                    return "BENCH_SCROLL_FAILED\r\n";
            }
            scrollFastUs = (nowUs() - t0) / 200.0;
        }
    }
    if (scrollFastUs <= 0) return "BENCH_SCROLL_INACTIVE_FAILED\r\n";
    app._workAreaPx = {};
    app._scrollOffset = 0.0f;
    app.LayoutAndPaint(false, nullptr);
    getMemKb(wsD, pD); // after Scroll

    // 4. Caret blink directly on the DIB (10,000 toggles)
    app._focusedInput = CID_LIGHT_HEX_INPUT;
    app._caretVisible = false;
    t0 = nowUs();
    for (int i = 0; i < 10000; ++i) {
        app._caretVisible = (i & 1) == 0;
        if (!app.ToggleCaretDirectPixels(false)) return "BENCH_CARET_FAILED\r\n";
    }
    double caretDirectUs = (nowUs() - t0) / 10000.0;

    // 5. Do not let LTO fold 100,000 identical comparisons into one.
    const SystemSnapshot snapCopy = app._snap;
    int eqHits = 0;
    t0 = nowUs();
    for (int i = 0; i < 100000; ++i) {
        std::atomic_signal_fence(std::memory_order_seq_cst);
        if (MbVisualEquals(app._snap, snapCopy) && MouseVisualEquals(app._snap.mouse, snapCopy.mouse) &&
            KeyboardVisualEquals(app._snap.keyboard, snapCopy.keyboard))
            ++eqHits;
    }
    double telemetryNoopUs = (nowUs() - t0) / 100000.0;

    auto listGfxDlls = []() {
        std::string mods;
        HMODULE hMods[256];
        DWORD cbNeeded = 0;
        if (EnumProcessModules(GetCurrentProcess(), hMods, sizeof(hMods), &cbNeeded)) {
            DWORD cnt = std::min<DWORD>(256, cbNeeded / sizeof(HMODULE));
            for (DWORD i = 0; i < cnt; ++i) {
                char mn[128] = {};
                if (GetModuleBaseNameA(GetCurrentProcess(), hMods[i], mn, sizeof(mn))) {
                    std::string s = ToLowerAscii(mn);
                    if (s.find("d2d") != std::string::npos || s.find("d3d") != std::string::npos ||
                        s.find("warp") != std::string::npos || s.find("dwrite") != std::string::npos ||
                        s.find("dxgi") != std::string::npos || s.find("wic") != std::string::npos ||
                        s.find("windowscodecs") != std::string::npos || s.find("ole") != std::string::npos ||
                        s.find("nv") == 0) {
                        if (!mods.empty()) mods += ",";
                        mods += mn;
                    }
                }
            }
        }
        return mods.empty() ? std::string("NONE") : mods;
    };

    if (!visit(Page::Mouse)) return "BENCH_WAKE_SETUP_FAILED\r\n";
    std::string modsActive = listGfxDlls();
    getMemKb(ws2, p2);

    // Release only render-target resources.
    double wsSoft = 0, pSoft = 0;
    app.ReleaseRenderTargetOnly();
    TrimProcessMemory();
    getMemKb(wsSoft, pSoft);
    double twSoft = nowUs();
    bool softWakeOk = app.LayoutAndPaint(false, &segDirty);
    double softWakeMs = (nowUs() - twSoft) / 1000.0;

    // Deep idle keeps the backing DIB but releases Direct2D and DirectWrite.
    app.HibernateGraphics();
    getMemKb(ws3, p3);
    std::string modsHib = listGfxDlls();

    // Repeat wake/partial paint/hibernate to detect resource leaks.
    bool wakeOk = softWakeOk;
    double wakeMsTotal = 0.0;
    for (int cycle = 0; cycle < 3; ++cycle) {
        double tw = nowUs();
        if (!app.LayoutAndPaint(false, &segDirty)) {
            wakeOk = false;
            break;
        }
        wakeMsTotal += (nowUs() - tw) / 1000.0;
        app.HibernateGraphics();
    }
    double wakeAvgMs = wakeMsTotal / 3.0;
    getMemKb(ws4, p4);

    char buf[2048];
    std::snprintf(buf, sizeof(buf),
                  "ColdInit+FirstFrame: %.2f ms (InitGfx=%.2f ms, FirstPaint=%.2f ms)\r\n"
                  "CachedBindVerify:    pxA=0x%08X pxB=0x%08X (%s)\r\n"
                  "BareBindDC(16x24):   %.1f us/frame\r\n"
                  "FullFrame_Offscreen: %.1f us/frame\r\n"
                  "FullFrame_LiveDWM:   %.1f us/frame\r\n"
                  "BriSliderDirty(500): %.1f us/frame\r\n"
                  "DpiSliderDirty(500): %.1f us/frame\r\n"
                  "SegmentDirty(500):   %.1f us/frame\r\n"
                  "HexTypeDirty(500):   %.1f us/frame\r\n"
                  "ScrollFastBlit(200): %.1f us/frame\r\n"
                  "CaretDirect(10000):  %.3f us/frame\r\n"
                  "TelemetryNoop(100k): %.4f us/poll (hits=%d)\r\n"
                  "Mem_PreGfx:          WS=%.1f KB, Private=%.1f KB\r\n"
                  "Mem_TracePrivKB:     First=%.0f Full=%.0f Dirty=%.0f Scroll=%.0f\r\n"
                  "Mem_ActivePainted:   WS=%.1f KB, Private=%.1f KB\r\n"
                  "Mem_IdleSoftTrim:    WS=%.1f KB, Private=%.1f KB (softWake=%.2f ms)\r\n"
                  "Mem_DeepHibernated:  WS=%.1f KB, Private=%.1f KB\r\n"
                  "Mem_Post3xWakeCycle: WS=%.1f KB, Private=%.1f KB (wakeOk=%s, deepWake=%.2f ms)\r\n"
                  "GfxDlls_Active:      %s\r\n"
                  "GfxDlls_Hibernated:  %s\r\n",
                  coldMs, initGfxMs, firstPaintMs, pxA, pxB, (pxA != pxB ? "OK_LIVE" : "STALE!"), bareFloorUs,
                  fullOffUs, fullLiveUs, briSliderUs, sliderDirtyUs, segDirtyUs, hexTypeUs, scrollFastUs,
                  caretDirectUs, telemetryNoopUs, eqHits, ws0, p0, pA, pB, pC, pD, ws2, p2, wsSoft, pSoft,
                  softWakeMs, ws3, p3, ws4, p4, wakeOk ? "YES" : "NO", wakeAvgMs, modsActive.c_str(),
                  modsHib.c_str());
    return std::string(buf);
}

} // namespace checore
