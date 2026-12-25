#include "panel/painter.hpp"
#include <cstdio>

namespace checore {
using namespace panel;

void D2dPanelApp::Painter::Header() {
    const float top = bounds.top;
    if (Visible(x, top, kContentW, 54)) {
        Icon(Glyph::Brand, x, top + 15, 25, p.main.fill);
        Icon(Glyph::Core, x, top + 15, 25, p.ink);
        Text(L"CheCore", app._tfBrand, x + 33, top + 10, 92, 34, p.ink);
        if (app._platform.aorusIce) {
            for (int j = 0; j < 3; ++j)
                Line(x + 118 + j * 3.8f, top + 32, x + 122 + j * 3.8f, top + 23, Alpha(p.main.fill, 95 + j * 55),
                     1.7f);
            Text(L"AORUS ICE", app._tfMonoXs, x + 136, top + 14, 85, 27, p.muted);
        }
    }
    auto tool = [&](ControlId id, Glyph glyph, float left, std::wstring_view tip) {
        Track(id, left, top + 11, 32, 32, true, tip, false);
        if (!Visible(left, top + 10, 32, 34)) return;
        const bool hot = app._hoverId == id, down = app._pressedId == id;
        if (hot || down) Box(left, top + 11, 32, 32, 8, down ? p.press : p.hover);
        Icon(glyph, left + 7, top + 18 + (down ? 1 : 0), 18,
             hot ? (id == CID_EXIT_BTN ? p.error : p.ink) : p.secondary);
    };
    tool(CID_REFRESH_BTN, Glyph::Refresh, x + kContentW - 108, L"重新检测全部硬件  F5");
    tool(CID_THEME_BTN, app._isDark ? Glyph::Sun : Glyph::Moon, x + kContentW - 70,
         app._isDark ? L"浅色外观" : L"深色外观");
    tool(CID_EXIT_BTN, Glyph::Power, x + kContentW - 32, L"退出 CheCore 和托盘");

    constexpr Glyph symbols[] = {Glyph::Mouse, Glyph::Keyboard, Glyph::Fan, Glyph::Light};
    constexpr auto labels = std::array{L"鼠标", L"键盘", L"散热", L"灯光"};
    constexpr float step = kContentW / 4;
    const float base = bounds.ViewTop();
    if (Row(base - 41, 41)) Line(x, base - 0.5f, x + kContentW, base - 0.5f, p.divider);
    for (int i = 0; i < 4; ++i) {
        const ControlId id = ControlId(CID_PAGE_MOUSE + i);
        const float sx = x + step * i;
        Track(id, sx, base - 41, step, 40, true, {}, false);
        if (!Visible(sx, base - 42, step, 42)) continue;
        const bool active = int(app._page) == i, hot = app._hoverId == id;
        const Color ink = active ? p.accent : hot ? p.ink : p.secondary;
        if (hot || app._pressedId == id)
            Box(sx + 3, base - 39, step - 6, 33, 8, app._pressedId == id ? p.press : p.hover);
        Icon(symbols[i], sx + step / 2 - 25, base - 31, 18, ink);
        Text(labels[i], app._tfTitle, sx + step / 2 - 2, base - 39, 44, 34, ink);
    }
    if (Row(base - 5, 5)) {
        bool moving = false;
        float stretch = 0, glow = 0;
        float pos = app._pageIndicator.Position(int(app._page), dt, animate, moving, stretch, glow, app._paintSeq);
        float half = 26 * (1 + stretch);
        const float left = x + step * (pos + 0.5f) - half;
        if (auto* band = app._brushes.spectrum; p.lights.Spectrum() && band) {
            band->SetStartPoint({left, base});
            band->SetEndPoint({left + half * 2, base});
            rt->FillRoundedRectangle(D2D1::RoundedRect({left, base - 3, left + half * 2, base}, 1.5f, 1.5f), band);
        } else
            Box(left, base - 3, half * 2, 3, 1.5f, p.main.fill);
        if (moving) InMotion(x, base - 4, kContentW, 4);
    }
}

void D2dPanelApp::Painter::Footer() {
    const float t = bounds.FooterY();
    if (Row(t, 1)) Line(x, t + 0.5f, x + kContentW, t + 0.5f, p.divider);
    Switch(CID_AUTOSTART_TOGGLE, app._autoStartToggleAnim, x + 1, t + 14, app._autoStartChecked,
           !app._autoStartBusy, L"开机时在托盘运行 CheCore");
    Text(L"开机自启", app._tfSmall, x + 46, t, 68, kFooterH, p.secondary);
    Track(CID_STATUS, x + 114, t + 8, kContentW - 114, 32, false, {}, false);
    if (!Row(t, kFooterH)) return;
    Color c = app._footerTone == 1   ? p.accent
              : app._footerTone == 2 ? p.amber
              : app._footerTone == 3 ? p.error
                                     : p.muted;
    bool positive = app._footerTone == 1;
    std::wstring dynamicStatus;
    std::wstring_view status = app._footerStatus;
    if (status.empty()) {
        const auto& snap = app._snap;
        bool ready = false;
        if (app._page == Page::Cooling) {
            ready = snap.isAdmin && snap.fans.connected;
            if (!ready)
                status = snap.isAdmin ? L"控制器未连接" : L"未授权";
            else {
                const int count = std::count_if(snap.fans.channels.begin(), snap.fans.channels.end(),
                                                [](const auto& ch) { return ch.rpm > 0; });
                dynamicStatus = count ? std::to_wstring(count) + L" 路风扇在线" : L"未检测到转速";
                status = dynamicStatus;
            }
        } else if (app._page == Page::Keyboard) {
            ready = snap.keyboard.connected;
            status = ready ? L"键盘已连接" : snap.keyboard.asleep ? L"键盘休眠中" : L"键盘已离线";
        } else if (app._page == Page::Lighting) {
            const bool ram = snap.isAdmin && snap.ramRgb.available;
            const bool kb = snap.keyboard.connected && !snap.keyboard.isBluetooth;
            ready = snap.motherboardRgb.connected || ram || kb;
            if (!ready)
                status = L"灯光设备未连接";
            else if (!app._config.lightsEnabled)
                status = L"灯光已关闭";
            else if (snap.motherboardRgb.connected && (ram || kb))
                status = (app._config.syncRamWithMotherboard && app._config.syncKbWithMotherboard)
                             ? L"全设备灯光同步"
                             : L"包含独立调色设备";
            else
                status = snap.motherboardRgb.connected ? L"主板灯控已连接"
                         : ram                         ? L"内存灯已连接"
                                                       : L"键盘灯控已连接";
        } else {
            ready = snap.mouse.connected;
            status = ready ? L"鼠标已连接" : L"鼠标已离线";
        }
        positive = ready;
        c = ready ? p.accent : p.muted;
    }
    const auto shortened = status.size() > 20 ? std::wstring(status.substr(0, 19)) + L"…" : std::wstring{};
    Text(shortened.empty() ? status : std::wstring_view(shortened), app._tfSmall, x + 114, t, kContentW - 128,
         kFooterH, c, Right);
    Dot(x + kContentW - 4, t + 24, 3, positive ? p.main.fill : c);
}

void D2dPanelApp::Painter::Confirm(float top, bool mouse) {
    const auto& m = app._snap.mouse;
    const auto& c = app._config;
    Box(x, top, kContentW, 54, 10, p.tile, p.outline);
    if (Row(top, 54)) {
        wchar_t summary[80]{};
        if (mouse) {
            std::swprintf(summary, std::size(summary), L"%d / %d / %d / %d / %d", c.dpiPresets[0], c.dpiPresets[1],
                          c.dpiPresets[2], c.dpiPresets[3], c.dpiPresets[4]);
            int hz = m.hasReportRate ? m.currentReportRateHz : c.preferredReportRateHz;
            Text(L"覆盖 S1  ·  默认档 " + std::to_wstring(app._selectedPresetSlot + 1) + L"  ·  " +
                     std::to_wstring(hz) + L" Hz",
                 app._tfSmall, x + 12, top + 5, 218, 21, p.ink);
            Text(summary, app._tfMonoXs, x + 12, top + 26, 224, 21, p.secondary);
        } else {
            Text(L"将当前灯效写入主板闪存？", app._tfBody, x + 12, top + 5, 218, 21, p.ink);
            Text(L"断电后仍会保留此设置", app._tfSmall, x + 12, top + 26, 220, 21, p.secondary);
        }
    }
    Button(mouse ? CID_CONFIRM_NO : CID_LIGHT_CANCEL, x + 239, top + 12, 55, 30, L"取消");
    Button(mouse ? CID_CONFIRM_YES : CID_LIGHT_CONFIRM, x + 302, top + 12, 60, 30, L"写入", Glyph::Count, true,
           mouse ? m.connected && m.hasOnboardProfiles && m.onboardProfileFormat == 4
                 : app._snap.motherboardRgb.connected);
}

void D2dPanelApp::Painter::MousePage() {
    const auto& m = app._snap.mouse;
    const auto& cfg = app._config;
    const float right = x + kContentW;
    const bool canDpi = m.connected && m.hasDpi;
    const int dpi = app._pendingDpi;
    if (Row(y + 142, 32)) {
        Caption(Glyph::Target, L"指针灵敏度", y + 146);
        wchar_t num[16];
        Text(canDpi ? FormatInt(num, dpi) : std::wstring_view(L"--"), app._tfMonoLg, right - 172, y + 140, 99, 36,
             canDpi ? p.ink : p.muted, Right);
        Text(L"DPI", app._tfMonoSm, right - 66, y + 148, 28, 26, p.muted);
    }
    Button(CID_DPI_FINETUNE_TOGGLE, right - 31, y + 144, 31, 30, {}, Glyph::Tune, app._dpiFineTuneOpen, true,
           L"精确输入 DPI 或编辑预设");
    Slider(CID_DPI_SLIDER, x, y + 181, kContentW, (dpi - 400) / 6000.0f, canDpi);
    if (Row(y + 205, 20)) {
        constexpr int ticks[] = {400, 1600, 3200, 4800, 6400};
        constexpr const wchar_t* names[] = {L"400", L"1600", L"3200", L"4800", L"6400"};
        for (int i = 0; i < 5; ++i) {
            float center = x + kSliderInset + (ticks[i] - 400) * (kContentW - 2 * kSliderInset) / 6000;
            Line(center, y + 205, center, y + 208, p.rail);
            float left = ClampF(center - 19, x, right - 38);
            Text(names[i], app._tfMonoXs, left, y + 209, 38, 15, p.muted, i == 0 ? Left : i == 4 ? Right : Center);
        }
    }
    if (record || Row(y + kPresetY, 34)) {
        std::array<Option, 5> opts;
        wchar_t labels[5][16]{};
        for (int i = 0; i < 5; ++i) opts[i] = {FormatInt(labels[i], cfg.dpiPresets[i]), canDpi};
        Segments(CID_DPI_PRESET_0, x, y + kPresetY, kContentW, 34, opts, app.FindDpiPresetSlot(dpi), app._tfMonoSm,
                 &app._dpiPresetLens);
    }
    float offset = 0;
    if (app._dpiFineTuneOpen) {
        const float t = y + 281;
        if (record || Row(t, 30)) {
            Text(L"精确值", app._tfSmall, x, t, 50, 30, p.secondary);
            Input(CID_DPI_CUSTOM_INPUT, x + 54, t, 90);
            Button(CID_DPI_CUSTOM_APPLY, x + 152, t, 70, 30, L"应用", Glyph::Count, true, canDpi);
            wchar_t saveLbl[16];
            Button(CID_DPI_CUSTOM_SAVE, x + 230, t, kContentW - 230, 30,
                   FormatInt(saveLbl, app._selectedPresetSlot + 1, L"存为档位 "), Glyph::Save, false, true,
                   L"更新此预设，保留其他档位");
        }
        offset += kFineH;
    }
    const float rate = y + kRateY + offset;
    if (Row(rate - 34, 26)) {
        Caption(Glyph::Pulse, L"回报率", rate - 34);
        if (m.connected && m.hasReportRate && m.currentReportRateHz > 0) {
            wchar_t interval[32];
            std::swprintf(interval, 32, L"%g ms", 1000.0 / m.currentReportRateHz);
            Text(interval, app._tfMonoSm, right - 100, rate - 34, 100, 26, p.muted, Right);
        }
    }
    if (record || Row(rate, 34)) {
        std::array<Option, 4> rates;
        constexpr auto hzLabels = std::array{L"125 Hz", L"250 Hz", L"500 Hz", L"1000 Hz"};
        int selected = -1;
        for (int i = 0; i < 4; ++i) {
            const auto& avail = m.supportedReportRatesHz;
            const bool supported = avail.empty() || std::find(avail.begin(), avail.end(), kRateVals[i]) != avail.end();
            rates[i] = {hzLabels[i], m.connected && m.hasReportRate && supported};
            if (m.currentReportRateHz == kRateVals[i]) selected = i;
        }
        Segments(CID_RATE_0, x, rate, kContentW, 34, rates, selected, app._tfMonoSm, &app._reportRateLens);
    }
    const float onboard = y + kOnboardY + offset;
    const bool has = m.connected && m.hasOnboardProfiles;
    if (Row(onboard, 62)) {
        Line(x, onboard, right, onboard, p.divider);
        Caption(Glyph::Chip, L"板载配置", onboard + 13);
        wchar_t slotBuf[48];
        std::wstring_view slot = has ? std::wstring_view(L"未读取槽位 1") : std::wstring_view(L"板载配置不可用");
        if (has && m.hasSlot1Data) {
            const int idx = std::clamp(m.onboardSlot1DefaultIndex, 0, 4);
            int n = std::swprintf(slotBuf, 48, L"S1  ·  %d DPI  ·  %d Hz", m.onboardSlot1Dpis[idx],
                                  m.onboardSlot1ReportRateHz);
            if (n > 0) slot = {slotBuf, static_cast<size_t>(std::min(n, 47))};
        }
        Text(slot, app._tfSmall, x, onboard + 40, 172, 19, p.muted);
    }
    if (record || Row(onboard + 19, 34)) {
        const std::array modes = {Option{L"板载", has, L"使用鼠标中保存的配置"},
                                  Option{L"主机", has, L"由主机软件控制"}};
        Segments(CID_ONBOARD_MODE, right - 196, onboard + 19, 104, 34, modes, has ? (m.isOnboardMode ? 0 : 1) : -1,
                 app._tfBody, &app._mouseModeLens);
        Button(CID_FLASH_SLOT1, right - 84, onboard + 19, 84, 34, L"写入 S1", Glyph::Save, true,
               has && m.onboardProfileFormat == 4, L"确认后写入 5 档 DPI 和回报率，并校验 CRC16");
    }
    if (app._confirmFlashVisible && (record || Row(onboard + 68, 54))) Confirm(onboard + 68, true);
}

void D2dPanelApp::Painter::KeyboardPage() {
    const auto& kb = app._snap.keyboard;
    const auto& c = app._config;
    const float right = x + kContentW;
    const bool online = kb.connected && !kb.isBluetooth;
    const bool synced = c.syncKbWithMotherboard;
    const bool lit = c.lightsEnabled && c.kbEnabled;

    const std::string& activeMode = synced ? c.mbMode : c.kbMode;
    const std::string& activeHex = synced ? c.mbColorHex : c.kbColorHex;
    const int activeBri = (synced && app._draggingSlider != CID_KB_BRI_SLIDER) ? app._liveBri : app._liveKbBri;
    const int activeSpd = (synced && app._draggingSlider != CID_KB_SPD_SLIDER)
                              ? std::clamp(1 + (app._liveSpd - 1) * 4 / 5, 1, 5)
                              : app._liveKbSpd;

    int selectedMode = -1;
    const char* matchMode = (synced && _stricmp(activeMode.c_str(), "Flash") == 0) ? "Twinkle" : activeMode.c_str();
    for (int i = 0; i < 5; ++i) {
        if (_stricmp(matchMode, kKbModeIds[i]) == 0) {
            selectedMode = i;
            break;
        }
    }

    if (record || Row(y + 142, 32)) {
        Caption(Glyph::Light, L"键盘背光", y + 144);
        if (lit && selectedMode < 0) {
            const wchar_t* extra = _stricmp(activeMode.c_str(), "Pulse") == 0       ? L"呼吸"
                                   : _stricmp(activeMode.c_str(), "ColorCycle") == 0 ? L"循环"
                                                                                     : nullptr;
            if (extra) Text(extra, app._tfSmall, x + 102, y + 146, 56, 24, p.accent);
        }
        Button(CID_KB_SYNC_BTN, right - 151, y + 142, 99, 30, synced ? L"同步主板" : L"独立调色",
               synced ? Glyph::Link : Glyph::Unlink, synced && online, online, L"切换同步主板或独立调色");
        Switch(CID_KB_ENABLE_TOGGLE, app._kbToggleAnim, right - 37, y + 147, lit, online,
               L"键盘背光开关");
    }
    if (record || Row(y + 180, 34)) {
        std::array<Option, 5> modes;
        for (int i = 0; i < 5; ++i) modes[i] = {kKbModeLabelsW[i], online, kKbModeTipsW[i]};
        Segments(CID_KB_MODE_0, x, y + 180, kContentW, 34, modes, lit ? selectedMode : -1, app._tfBody,
                 &app._kbModeLens);
    }

    if (record || Row(y + 224, 30)) {
        Swatches(CID_KB_SWATCH_0, x, y + 224, kContentW, activeHex, online);
    }

    auto slider = [&](ControlId id, float top, std::wstring_view name, int value, bool speed, bool enabled) {
        if (!record && !Row(top, 24)) return;
        Text(name, app._tfBody, x, top, 54, 24, enabled ? p.secondary : p.muted);
        Slider(id, x + 54, top, kContentW - 102, speed ? (value - 1) / 4.0f : value / 100.0f, enabled);
        if (Row(top, 24)) {
            wchar_t num[16];
            Text(!enabled ? std::wstring_view(L"—")
                 : speed  ? FormatInt(num, value, L"L")
                          : FormatInt(num, value, {}, L"%"),
                 app._tfMonoSm, right - 42, top, 42, 24, p.ink, Right);
        }
    };
    const bool animatedMode = _stricmp(activeMode.c_str(), "Static") != 0 && _stricmp(activeMode.c_str(), "Off") != 0;
    slider(CID_KB_BRI_SLIDER, y + 264, L"亮度", activeBri, false, online);
    slider(CID_KB_SPD_SLIDER, y + 298, L"速度", activeSpd, true, online && lit && animatedMode);

    const float sy = y + 334;
    const bool canSet = online && kb.hasSettings;
    if (Row(sy, 32)) {
        Line(x, sy, right, sy, p.divider);
        Caption(Glyph::Chip, L"自动休眠", sy + 10);
        wchar_t num[16];
        Text(!canSet                ? std::wstring_view(L"—")
             : kb.sleepMinutes == 0 ? std::wstring_view(L"不休眠")
                                    : FormatInt(num, kb.sleepMinutes, {}, L" 分钟"),
             app._tfSmall, right - 88, sy + 10, 88, 24, p.muted, Right);
    }
    int sleepIdx = -1;
    if (canSet) {
        for (int i = 0; i < 5; ++i)
            if (kb.sleepMinutes == kKbSleepVals[i]) {
                sleepIdx = i;
                break;
            }
    }
    if (record || Row(sy + 39, 32)) {
        std::array<Option, 5> sleeps;
        for (int i = 0; i < 5; ++i) sleeps[i] = {kKbSleepLabelsW[i], canSet};
        Segments(CID_KB_SLEEP_0, x, sy + 39, kContentW, 32, sleeps, sleepIdx, app._tfSmall, &app._kbSleepLens);
    }

    const float by = sy + 79;
    if (record || Row(by, 32)) {
        Text(L"旋钮", app._tfBody, x, by, 38, 32, canSet ? p.secondary : p.muted);
        const std::array knobs = {Option{L"音量", canSet, L"旋钮调节系统音量与静音"},
                                  Option{L"灯效", canSet, L"旋钮调节背光亮度与灯效"}};
        Segments(CID_KB_KNOB_MEDIA, x + 40, by, 112, 32, knobs, canSet ? (kb.knobLightingMode ? 1 : 0) : -1,
                 app._tfSmall, &app._kbKnobLens);
        Text(L"锁 Win", app._tfBody, right - 98, by, 54, 32, canSet ? p.secondary : p.muted, Right);
        Switch(CID_KB_WINLOCK_TOGGLE, app._kbWinLockAnim, right - 37, by + 6, canSet && kb.winKeyLocked, canSet,
               L"锁定或解锁 Windows 键");
    }

    const float dy = by + 40;
    if (record || Row(dy, 32)) {
        Text(L"防抖", app._tfBody, x, dy, 38, 32, canSet ? p.secondary : p.muted);
        const std::array debounces = {Option{kKbDebounceLabelsW[0], canSet, kKbDebounceTipsW[0]},
                                      Option{kKbDebounceLabelsW[1], canSet, kKbDebounceTipsW[1]},
                                      Option{kKbDebounceLabelsW[2], canSet, kKbDebounceTipsW[2]}};
        int debIdx = -1;
        if (canSet) debIdx = kb.debounceLevel <= 2 ? 0 : kb.debounceLevel >= 6 ? 2 : 1;
        Segments(CID_KB_DEBOUNCE_0, x + 40, dy, kContentW - 40, 32, debounces, debIdx, app._tfSmall,
                 &app._kbDebounceLens);
    }
}

void D2dPanelApp::Painter::CoolingPage() {
    const auto& fans = app._snap.fans;
    const float right = x + kContentW;
    const bool live = app._snap.isAdmin && fans.connected;
    const auto& current = app._pendingFanProfile.empty() ? app._config.fanProfile : app._pendingFanProfile;
    const bool custom = current == "Custom";
    if (Row(y + 144, 26)) {
        Caption(Glyph::Tune, L"风扇模式", y + 144);
        Text(custom ? L"自定义"
             : live ? Utf8ToWide(fans.chipName)
                    : L"",
             app._tfSmall, right - 110, y + 144, 110, 26, custom ? p.accent : p.muted, Right);
    }
    if (record || Row(y + 177, 34)) {
        std::array<Option, 5> profiles;
        int selected = -1;
        for (int i = 0; i < 5; ++i) {
            bool missing = i == 0 && !fans.hasTrustedBiosBaseline;
            profiles[i] = {kFanProfLabelsW[i], live && !missing,
                           live && missing ? L"本次启动未获取 BIOS 基线，请重启电脑后重试" : L""};
            if (current == kFanProfIds[i]) selected = i;
        }
        Segments(CID_FAN_PROFILE_0, x, y + 177, kContentW, 34, profiles, selected, app._tfBody, &app._fanProfileLens);
    }

    if (!live) {
        Box(x, y + 236, kContentW, 172, 14, p.tile);
        Icon(Glyph::Shield, x + 172, y + 253, 28, p.muted);
        Text(app._snap.isAdmin ? L"未检测到风扇控制器" : L"需要管理员权限", app._tfTitle, x, y + 286, kContentW, 24,
             p.ink, Center);
        auto msg = app._snap.isAdmin ? (fans.error.empty() ? L"检查主板支持情况并重新检测" : Utf8ToWide(fans.error))
                                     : L"授权后可以读取温度并调节风扇转速";
        Text(msg, app._tfSmall, x + 8, y + 314, kContentW - 16, 20, p.secondary, Center);
        if (!app._snap.isAdmin)
            Button(CID_ADMIN_ELEVATE, x + 124, y + 354, 124, 32, L"授权并重启", Glyph::Count, true);
        return;
    }
    Caption(Glyph::Fan, L"风扇通道", y + 225);
    Button(CID_FAN_ALL_TOGGLE, right - 80, y + 224, 80, 28, app._showAllFans ? L"仅看在线" : L"全部通道",
           Glyph::Count, app._showAllFans);
    int count = 0;
    constexpr float tileW = (kContentW - 8) / 2;
    for (const auto& ch : fans.channels) {
        if (ch.index < 0 || ch.index >= 6 || (!app._showAllFans && !ch.isPresent)) continue;
        float l = x + (count % 2) * (tileW + 8), t = y + kFanListY + (count / 2) * kFanStep;
        ++count;
        auto id = ControlId(CID_FAN_TILE_0 + ch.index);
        Track(id, l, t, tileW, 82, true, L"展开或收起此通道的温控设置");
        if (!Visible(l - 1, t - 1, tileW + 2, 84)) continue;
        bool active = app._fanDrawerOpen && app._selectedFanIndex == ch.index;
        bool hot = app._hoverId == id;
        Box(l, t, tileW, 82, 11, active ? p.tint : p.tile, active ? p.outline : hot ? p.border : 0);
        if (hot || app._pressedId == id) Box(l, t, tileW, 82, 11, app._pressedId == id ? p.press : p.hover);
        Color ink = ch.isPresent ? p.ink : p.muted;
        Text(Utf8ToWide(ch.name), app._tfBody, l + 12, t + 7, 78, 20, ink);
        Text(!ch.isPresent        ? L"无转速"
             : !ch.isAuto         ? L"定速"
             : ch.hasExtraVectors ? L"BIOS 多段"
                                  : L"智能曲线",
             app._tfMicro, l + 89, t + 7, tileW - 101, 20, !ch.isAuto && ch.isPresent ? p.accent : p.muted, Right);
        wchar_t rpmBuf[16], dutyBuf[16];
        Text(ch.rpm > 0 ? FormatInt(rpmBuf, ch.rpm) : std::wstring_view(L"--"), app._tfBrand, l + 12, t + 29, 55, 27,
             ink);
        Text(L"RPM", app._tfMonoXs, l + 69, t + 33, 33, 22, p.muted);
        Text(ch.isPresent ? FormatInt(dutyBuf, ch.effectivePercent, ch.isAuto ? L"~" : L"", L"%")
                          : std::wstring_view(L"--"),
             app._tfMonoSm, l + 108, t + 30, tileW - 120, 26, p.secondary, Right);
        float ratio = ch.isPresent ? ClampF(ch.effectivePercent / 100.0f, 0, 1) : 0;
        Box(l + 12, t + 65, tileW - 24, 4, 2, p.rail);
        Box(l + 12, t + 65, (tileW - 24) * ratio, 4, 2, ratio >= 0.85f ? p.amber : p.main.fill);
    }
    if (!count)
        Text(L"未检测到转速，选择「全部通道」查看插座", app._tfBody, x, y + kFanListY, kContentW, 70, p.muted,
             Center);
    if (app._fanDrawerOpen) FanDrawer(y + app.FanDrawerY());
}

void D2dPanelApp::Painter::FanDrawer(float top) {
    const int idx = app._selectedFanIndex;
    const bool critical = SuperIoFanController::IsCriticalAutonomousOnlyChannel(idx);
    const bool manual = app.FanManual();
    const float right = x + kContentW;
    Box(x, top, kContentW, manual ? 100 : 170, 12, p.tile, p.border);
    const auto& cfg = app._config.customChannels[idx];
    if (Row(top + 10, 30)) Text(Utf8ToWide(cfg.name), app._tfTitle, x + 13, top + 11, 140, 28, p.ink);
    const std::array modes{Option{L"智能曲线"},
                           Option{L"定速", !critical, critical ? L"CPU、CPU OPT 和水泵仅允许硬件温控" : L""}};
    Segments(CID_FAN_DRAWER_AUTO, right - 175, top + 10, 128, 30, modes, manual ? 1 : 0, app._tfSmall);
    Button(CID_FAN_DRAWER_CLOSE, right - 40, top + 10, 30, 30, {}, Glyph::Close, false, true, L"收起精调");
    int start = app._liveCurveStartTemp, full = app._liveCurveFullTemp;
    int duty = app._liveCurveStartPct;
    const int maxFull = critical ? 80 : 85;
    auto row = [&](ControlId id, float t, std::wstring_view label, int value, int min, int max,
                   const wchar_t* unit) {
        if (!record && !Row(t, 24)) return;
        Text(label, app._tfSmall, x + 13, t, 61, 24, p.secondary);
        Slider(id, x + 74, t, kContentW - 134, (value - min) / float(max - min));
        if (Row(t, 24)) {
            wchar_t num[16];
            Text(FormatInt(num, value, {}, unit), app._tfMonoSm, right - 55, t, 42, 24, p.ink, Right);
        }
    };
    if (manual) {
        row(CID_FAN_MANUAL_SLIDER, top + 55, L"占空比", app._liveFanManual, 25, 100, L"%");
    } else {
        if (Row(top + 36, 30)) {
            Text(critical ? L"硬件温控  ·  最低 25%  ·  最高 80°C" : L"硬件温控  ·  最低 25%  ·  最高 85°C",
                 app._tfMicro, x + 13, top + 42, 218, 22, p.muted);
            // Preview the pending two-point ramp. BIOS multi-vector curves are never
            // presented as telemetry from this preview.
            float l = right - 128, t = top + 47, a = l + (start - 15) * 1.50f, b = l + (full - 15) * 1.50f;
            float low = t + 20 * (100 - duty) / 100;
            Line(l, t + 20, l + 111, t + 20, p.rail);
            Line(l, low, a, low, p.accent, 1.6f);
            Line(a, low, b, t, p.accent, 1.6f);
            Line(b, t, l + 111, t, p.accent, 1.6f);
            Dot(a, low, 2.4f, p.accent);
            Dot(b, t, 2.4f, p.accent);
        }
        row(CID_FAN_CURVE_START_PCT, top + 75, L"基础占空比", duty, 25, 90, L"%");
        row(CID_FAN_CURVE_START_TEMP, top + 105, L"起升温度", start, 20, 60, L"°C");
        row(CID_FAN_CURVE_FULL_TEMP, top + 135, L"满速温度", full, 45, maxFull, L"°C");
    }
}

void D2dPanelApp::Painter::LightingPage() {
    const auto& c = app._config;
    const float right = x + kContentW;
    const bool board = app._snap.motherboardRgb.connected;
    const bool ram = app._snap.ramRgb.available && app._snap.isAdmin;
    const bool synced = c.syncRamWithMotherboard;
    const float offset = app._confirmLightVisible ? kConfirmH : 0;
    const float t = y + 230 + offset;
    // The first pass records every hit. Later tiles can skip entire rows,
    // including the mode lookup during typing and brightness changes.
    if (record || Row(y + 142, 30)) {
        Caption(Glyph::Light, L"主板灯效", y + 144);
        Button(CID_LIGHT_SAVE_FLASH, right - 100, y + 142, 100, 29, L"写入闪存", Glyph::Save, false, board,
               L"写入主板闪存，断电后保留");
    }
    const bool modesVisible = record || Row(y + 177, 34);
    int selected = -1;
    if (modesVisible || Row(t + 80, 24)) {
        for (int i = 0; i < 5; ++i)
            if (_stricmp(c.mbMode.c_str(), kMbModeIds[i]) == 0) {
                selected = i;
                break;
            }
    }
    if (modesVisible) {
        std::array<Option, 5> modes;
        for (int i = 0; i < 5; ++i) modes[i] = {kMbModeLabelsW[i]};
        Segments(CID_LIGHT_MODE_0, x, y + 177, kContentW, 34, modes, c.lightsEnabled ? selected : -1, app._tfBody,
                 &app._lightModeLens);
    }
    if (app._confirmLightVisible && (record || Row(y + 221, 54))) Confirm(y + 221, false);
    if (record || Row(t, 30)) {
        Swatches(CID_LIGHT_SWATCH_0, x, t, kContentW - 133, c.mbColorHex, true);
        Input(CID_LIGHT_HEX_INPUT, right - 118, t, 80);
        Button(CID_LIGHT_HEX_APPLY, right - 32, t, 32, 30, {}, Glyph::Check,
               app._focusedInput == CID_LIGHT_HEX_INPUT, true, L"应用颜色");
    }

    auto slider = [&](ControlId id, float top, std::wstring_view name, int value, bool speed, bool enabled) {
        if (!record && !Row(top, 24)) return;
        Text(name, app._tfBody, x, top, 54, 24, enabled ? p.secondary : p.muted);
        Slider(id, x + 54, top, kContentW - 102, speed ? (value - 1) / 5.0f : value / 100.0f, enabled);
        if (Row(top, 24)) {
            wchar_t num[16];
            Text(!enabled ? std::wstring_view(L"—")
                 : speed  ? FormatInt(num, value, L"L")
                          : FormatInt(num, value, {}, L"%"),
                 app._tfMonoSm, right - 42, top, 42, 24, p.ink, Right);
        }
    };
    slider(CID_LIGHT_BRI_SLIDER, t + 44, L"亮度", app._liveBri, false, true);
    slider(CID_LIGHT_SPD_SLIDER, t + 80, L"速度", app._liveSpd, true, c.lightsEnabled && selected > 0);

    const float ry = y + kRamY + offset;
    if (Row(ry, 64)) {
        Line(x, ry, right, ry, p.divider);
        Caption(Glyph::Ram, L"内存灯光", ry + 15);
        std::wstring info;
        if (!app._snap.isAdmin)
            info = L"需要管理员权限";
        else if (!ram)
            info = L"未检测到兼容的内存灯";
        else {
            const auto count = app._snap.ramRgb.dimms.size();
            const bool matches = count && count == app._platform.dimmCount;
            info = matches && app._platform.asgardDdr5 ? L"Asgard DDR5" : L"DDR5";
            if (count) {
                info += L"  ·  " + std::to_wstring(count);
                if (matches && app._platform.moduleGiB)
                    info += L" × " + std::to_wstring(app._platform.moduleGiB) + L" GB";
                else
                    info += L" 条";
            }
        }
        Text(info, app._tfSmall, x + 25, ry + 41, 185, 20, p.muted);
    }
    if (!app._snap.isAdmin) {
        Button(CID_ADMIN_ELEVATE, right - 104, ry + 20, 104, 32, L"授权并重启", Glyph::Count, true);
    } else {
        Button(CID_RAM_SYNC_BTN, right - 157, ry + 20, 103, 32, synced ? L"同步主板" : L"独立调色",
               synced ? Glyph::Link : Glyph::Unlink, synced && ram, ram, L"切换同步或独立调色");
        Switch(CID_RAM_ENABLE_TOGGLE, app._ramToggleAnim, right - 37, ry + 26, c.ramEnabled, ram,
               L"内存灯开关，受总开关控制");
        if (ram && c.ramEnabled && !synced) {
            Swatches(CID_RAM_SWATCH_0, x, ry + 76, kContentW, c.ramColorHex, true);
            slider(CID_RAM_BRI_SLIDER, ry + 117, L"亮度", app._liveRamBri, false, true);
        }
    }

    const float ramExtra = (ram && c.ramEnabled && !synced) ? kRamEditH : 0;
    const float ky = ry + 68 + ramExtra;
    const auto& kb = app._snap.keyboard;
    const bool kbOnline = kb.connected && !kb.isBluetooth;
    const bool kbSynced = c.syncKbWithMotherboard;
    if (Row(ky, 64)) {
        Line(x, ky, right, ky, p.divider);
        Caption(Glyph::Keyboard, L"键盘灯光", ky + 15);
        std::wstring kinfo = kb.connected ? (kb.isWired       ? L"ilovbee B87  ·  USB 有线"
                                             : kb.isBluetooth ? L"ilovbee B87  ·  蓝牙（仅电量）"
                                                              : L"ilovbee B87  ·  2.4G")
                             : kb.asleep  ? L"ilovbee B87  ·  休眠中"
                                          : L"未检测到兼容键盘";
        Text(kinfo, app._tfSmall, x + 25, ky + 41, 185, 20, p.muted);
    }
    Button(CID_LIGHT_KB_SYNC_BTN, right - 157, ky + 20, 103, 32, kbSynced ? L"同步主板" : L"独立调色",
           kbSynced ? Glyph::Link : Glyph::Unlink, kbSynced && kbOnline, kbOnline, L"切换同步或独立调色");
    Switch(CID_LIGHT_KB_ENABLE_TOGGLE, app._lightKbToggleAnim, right - 37, ky + 26, c.lightsEnabled && c.kbEnabled,
           kbOnline, L"键盘灯开关，受总开关控制");
    if (kbOnline && c.kbEnabled && !kbSynced) {
        Swatches(CID_LIGHT_KB_SWATCH_0, x, ky + 76, kContentW, c.kbColorHex, true);
        slider(CID_LIGHT_KB_BRI_SLIDER, ky + 117, L"亮度", app._liveKbBri, false, true);
    }
}

void D2dPanelApp::Painter::Overlays() {
    if (auto* h = app.Hit(app._keyFocus); h && h->enabled) {
        if (h->inScrollArea)
            rt->PushAxisAlignedClip({x - 5, bounds.ViewTop(), x + kContentW + 5, bounds.FooterY()},
                                    D2D1_ANTIALIAS_MODE_ALIASED);
        Box(h->x - 2, h->y - 2, h->w + 4, h->h + 4, 8, 0, p.accent, 1.5f);
        if (h->inScrollArea) rt->PopAxisAlignedClip();
    }
    if (!app._tooltipShown) return;
    const auto* h = app.Hit(app._hoverId);
    if (!h) return;
    std::wstring_view tip = h->id == CID_STATUS ? app._footerStatus : h->tooltip;
    if (tip.empty()) return;
    float width = std::min(kContentW, static_cast<float>(tip.size()) * 11 + 24);
    float height = 28;
    auto* layout = app.GetCachedTextLayout(tip, app._tfSmall, kContentW - 24, 24, Center);
    if (!layout) return;
    DWRITE_TEXT_METRICS m{};
    if (SUCCEEDED(layout->GetMetrics(&m))) width = std::min(kContentW, std::ceil(m.width) + 24);
    // Infrequent long hardware errors can wrap. Use a separate layout key so
    // normal single-line controls never inherit the tooltip's wrapping mode.
    if (m.width > kContentW - 24) {
        layout = app.GetCachedTextLayout(tip, app._tfSmall, kContentW - 24, 132, Center);
        if (!layout) return;
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        if (SUCCEEDED(layout->GetMetrics(&m))) height = std::min(144.0f, std::ceil(m.height) + 12);
    }
    float l = ClampF(h->x + (h->w - width) * 0.5f, x, x + kContentW - width);
    float t = h->y - height - 6;
    if (t < bounds.top + 6) t = h->y + h->h + 6;
    Box(l, t, width, height, 8, 0xFF263441, 0x505D7588);
    if (height > 28) {
        const float top = t + (height - 132) * 0.5f;
        rt->PushAxisAlignedClip({l, t + 4, l + width, t + height - 4}, D2D1_ANTIALIAS_MODE_ALIASED);
        rt->DrawTextLayout({l + 12, top}, layout, Ink(0xFFF4F8FC), D2D1_DRAW_TEXT_OPTIONS_NO_SNAP);
        rt->PopAxisAlignedClip();
    } else
        Text(tip, app._tfSmall, l + 8, t, width - 16, height, 0xFFF4F8FC, Center);
}

void D2dPanelApp::Painter::Paint(bool interior, bool live) {
    const float l = bounds.left, t = bounds.top, h = bounds.Height() - bounds.bottom - t;
    // Away from the rounded corners, the live DWM surface is a solid
    // strip with two straight edges. Avoid rasterizing the full outline.
    const bool straight = live && clip.top >= bounds.radius && clip.bottom <= h - bounds.radius;
    if (interior || straight) {
        rt->Clear(Rgba(p.chassis));
        if (!interior) {
            rt->FillRectangle({0, clip.top, 1, clip.bottom}, Ink(p.border));
            rt->FillRectangle({kChassisW - 1, clip.top, kChassisW, clip.bottom}, Ink(p.border));
        }
    } else {
        rt->Clear(Rgba(app._offscreenMode ? p.backdrop : 0));
        if (!live) {
            // Outside shadow only. All interactive pixels use one backing tint.
            for (int i = 1; i <= 7; ++i) {
                float d = 0.8f * i + i * i * 0.14f;
                Box(l - d, t - d * 0.3f, kChassisW + 2 * d, h + 1.8f * d, bounds.radius + d,
                    app._isDark ? 0x10000000 : 0x07153B4C);
            }
        }
        Box(l, t, kChassisW, h, bounds.radius, p.chassis);
        Box(l + 0.5f, t + 0.5f, kChassisW - 1, h - 1, bounds.radius - 0.5f, 0, p.border);
    }
    if (record || clip.top < bounds.ViewTop()) Header();
    if (record || (clip.top < bounds.FooterY() && clip.bottom > bounds.ViewTop())) {
        rt->PushAxisAlignedClip({l, bounds.ViewTop(), l + kChassisW, bounds.FooterY()},
                                D2D1_ANTIALIAS_MODE_ALIASED);
        if (record || Row(y + kHeroTop, kHeroH)) Hero();
        switch (app._page) {
        case Page::Mouse:
            MousePage();
            break;
        case Page::Keyboard:
            KeyboardPage();
            break;
        case Page::Cooling:
            CoolingPage();
            break;
        case Page::Lighting:
            LightingPage();
            break;
        }
        if (bounds.MaxScroll() > 0 && Visible(l + kChassisW - 8, bounds.ViewTop(), 8, bounds.viewHeight)) {
            float barH = std::max(24.0f, (bounds.viewHeight - 12) * bounds.viewHeight / bounds.bodyHeight);
            float barY =
                bounds.ViewTop() + 6 + app._scrollOffset * (bounds.viewHeight - 12 - barH) / bounds.MaxScroll();
            Box(l + kChassisW - 6, barY, 3, barH, 1.5f, Alpha(p.muted, 107));
        }
        rt->PopAxisAlignedClip();
    }
    if (record || clip.bottom > bounds.FooterY()) Footer();
    Overlays();
}

} // namespace checore
