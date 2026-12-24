#pragma once

#include <windows.h>
#include <algorithm>
#include <cstdint>

namespace checore::panel {

enum class Page { Mouse, Keyboard, Cooling, Lighting };

inline constexpr float kShadowPadL = 18, kShadowPadR = 18, kShadowPadT = 16, kShadowPadB = 20;
inline constexpr float kChassisW = 408, kPadX = 18, kContentW = kChassisW - kPadX * 2;
inline constexpr float kHeaderH = 94, kViewportH = 450, kFooterH = 48;
inline constexpr float kSliderInset = 9;
inline constexpr float kHeroTop = 16, kHeroH = 112;
inline constexpr float kFineH = 52, kConfirmH = 64, kFanStep = 90, kRamEditH = 78, kKbEditH = 78;
inline constexpr float kPresetY = 234, kRateY = 318, kOnboardY = 372;
inline constexpr float kFanListY = 262, kRamY = 354;

inline constexpr UINT_PTR kTimerAnim = 201, kTimerMbPoll = 202, kTimerMousePoll = 203, kTimerCaret = 204,
                          kTimerHoverTip = 205, kTimerIdleTrim = 206, kTimerDeepHibernate = 207,
                          kTimerKbCommit = 208, kTimerKbKeepalive = 209;
inline constexpr UINT WM_APP_UI_CALLBACK = WM_APP + 50, WM_APP_PAINT_PANEL = WM_APP + 51;

inline constexpr const char* kSwatchHexes[] = {"#DCEEFF", "#FFFFFF", "#38BDF8", "#2563EB",
                                               "#22C55E", "#F59E0B", "#EF4444", "#A855F7"};
inline constexpr const char* kSwatchNamesU8[] = {"冰蓝",   "纯白", "天蓝",   "钴蓝",
                                                 "翡翠绿", "琥珀", "珊瑚红", "紫罗兰"};
inline constexpr const wchar_t* kSwatchNamesW[] = {L"冰蓝",   L"纯白", L"天蓝",   L"钴蓝",
                                                   L"翡翠绿", L"琥珀", L"珊瑚红", L"紫罗兰"};
inline constexpr const char* kMbModeIds[] = {"Static", "Pulse", "ColorCycle", "Wave", "Flash"};
inline constexpr const wchar_t* kMbModeLabelsW[] = {L"常亮", L"呼吸", L"循环", L"波浪", L"闪烁"};
inline constexpr const char* kKbModeIds[] = {"Static", "Ripple", "Twinkle", "Wave", "Reactive"};
inline constexpr const wchar_t* kKbModeLabelsW[] = {L"常亮", L"涟漪", L"繁星", L"波浪", L"单点"};
inline constexpr const wchar_t* kKbModeTipsW[] = {L"单色常亮背光", L"按键触发扩散涟漪", L"全盘星点呼吸闪烁",
                                                  L"随波逐流灯效", L"按键触发亮灯，未按键时熄灭"};
inline constexpr int kKbSleepVals[] = {1, 3, 5, 10, 0};
inline constexpr const wchar_t* kKbSleepLabelsW[] = {L"1 分", L"3 分", L"5 分", L"10 分", L"不休眠"};
inline constexpr int kKbDebounceVals[] = {1, 4, 8};
inline constexpr const wchar_t* kKbDebounceLabelsW[] = {L"极速", L"均衡", L"稳健"};
inline constexpr const wchar_t* kKbDebounceTipsW[] = {L"1 档最低延迟，适合竞技游戏", L"4 档均衡防抖（出厂默认）",
                                                      L"8 档强力防误双击"};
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

} // namespace checore::panel
