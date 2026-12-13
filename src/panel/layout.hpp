#pragma once

#include <windows.h>
#include <algorithm>
#include <cstdint>

namespace checore::panel {

enum class Page { Mouse, Cooling, Lighting };

inline constexpr float kShadowPadL = 18, kShadowPadR = 18, kShadowPadT = 16, kShadowPadB = 20;
inline constexpr float kChassisW = 408, kPadX = 18, kContentW = kChassisW - kPadX * 2;
inline constexpr float kHeaderH = 94, kViewportH = 450, kFooterH = 48;
inline constexpr float kSliderInset = 9;
inline constexpr float kHeroTop = 16, kHeroH = 112;
inline constexpr float kFineH = 52, kConfirmH = 64, kFanStep = 90, kRamEditH = 78;
inline constexpr float kPresetY = 234, kRateY = 318, kOnboardY = 372;
inline constexpr float kFanListY = 262, kRamY = 354;

inline constexpr UINT_PTR kTimerAnim = 201, kTimerMbPoll = 202, kTimerMousePoll = 203, kTimerCaret = 204,
                          kTimerHoverTip = 205, kTimerIdleTrim = 206, kTimerDeepHibernate = 207;
inline constexpr UINT WM_APP_UI_CALLBACK = WM_APP + 50, WM_APP_PAINT_PANEL = WM_APP + 51;

inline constexpr const char* kSwatchHexes[] = {"#DCEEFF", "#FFFFFF", "#38BDF8", "#2563EB",
                                               "#22C55E", "#F59E0B", "#EF4444", "#A855F7"};
inline constexpr const char* kSwatchNamesU8[] = {"冰蓝",   "纯白", "天蓝",   "钴蓝",
                                                 "翡翠绿", "琥珀", "珊瑚红", "紫罗兰"};
inline constexpr const char* kMbModeIds[] = {"Static", "Pulse", "ColorCycle", "Wave", "Flash"};
inline constexpr const wchar_t* kMbModeLabelsW[] = {L"常亮", L"呼吸", L"循环", L"波浪", L"闪烁"};
inline constexpr const char* kFanProfIds[] = {"Bios", "Silent", "Standard", "Turbo", "Full"};
inline constexpr const wchar_t* kFanProfLabelsW[] = {L"BIOS", L"静音", L"标准", L"性能", L"满速"};
inline constexpr int kRateVals[] = {125, 250, 500, 1000};

inline constexpr float ClampF(float v, float lo, float hi) {
    return std::clamp(v, lo, hi);
}

// One coordinate system for paint, hit testing, scroll clipping and keyboard focus.
struct Layout {
    float left, top, bottom, right;
    float bodyHeight;
    float viewHeight;
    float radius;
    float ViewTop() const { return top + kHeaderH; }
    float FooterY() const { return ViewTop() + viewHeight; }
    float Width() const { return left + kChassisW + right; }
    float Height() const { return FooterY() + kFooterH + bottom; }
    float MaxScroll() const { return std::max(0.0f, bodyHeight - viewHeight); }
};

using Color = uint32_t;
struct Palette {
    Color backdrop, chassis, border, divider, tile, rail, field, hover, press;
    Color ink, secondary, muted, disabled;
    Color accent, onAccent, tint, outline, amber, error;
    Color heroStart, heroEnd, heroLine, heroGlow;
};
inline constexpr Palette kDark{0xFF0B0D13, 0xFC151720, 0x2CFFFFFF, 0x1FFFFFFF, 0xFF222530, 0xFF3C4051,
                               0xFF11131B, 0x12FFFFFF, 0x20FFFFFF, 0xFFF9F8FF, 0xFFC3C7D4, 0xFFA8AABB,
                               0xFF86899B, 0xFFC79BFF, 0xFF271239, 0xFF3B2957, 0xFF9670CB, 0xFFF2BF71,
                               0xFFFF859D, 0xFF242432, 0xFF393051, 0x617C729C, 0xFFB580FF};
inline constexpr Palette kLight{0xFFE2E5EF, 0xFEFCFCFF, 0x28111B38, 0x231B2243, 0xFFEEF0F6, 0xFFD8DAE6,
                                0xFFFFFFFF, 0x0E1B2240, 0x181B2240, 0xFF171B2C, 0xFF424B63, 0xFF626B82,
                                0xFF798397, 0xFF7737C7, 0xFFFFFFFF, 0xFFEFE5FD, 0xFFA77ADE, 0xFF994E00,
                                0xFFB8254B, 0xFFF2F5FC, 0xFFE2DCFA, 0x50ABA8D3, 0xFFC29DFF};

} // namespace checore::panel
