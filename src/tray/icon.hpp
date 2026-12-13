#pragma once
#include "core/types.hpp"

namespace checore {

// Render premultiplied BGRA directly into the tray DIB, without a graphics DLL.
void RasterizeBattery(uint32_t* out, int size, const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar);
HICON CreateBatteryTrayIcon(const MouseSnapshot& mouse, int lowThreshold, bool lightTaskbar);

} // namespace checore
