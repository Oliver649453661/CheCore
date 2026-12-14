#pragma once
#include "core/types.hpp"
#include "core/theme.hpp"

namespace checore {

// Include the selected light even at constant battery level.
uint64_t BatteryIconKey(const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar, theme::Lights lights);

// Render premultiplied BGRA directly into the tray DIB, without a graphics DLL.
void RasterizeBattery(uint32_t* out, int size, const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar,
                      theme::Lights lights);
HICON CreateBatteryTrayIcon(const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar, theme::Lights lights);

} // namespace checore
