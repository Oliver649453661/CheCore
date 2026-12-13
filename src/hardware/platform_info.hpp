#pragma once

#include <cstdint>
#include <span>
#include <string>

namespace checore {

// Descriptive metadata only. It must never select a bus, a register layout
// or decide whether writing to a device is allowed.
struct PlatformInfo {
    bool aorusIce = false;
    std::string cpuLabel;
    unsigned dimmCount = 0;
    unsigned moduleGiB = 0;
    bool asgardDdr5 = false;

    static PlatformInfo Detect();
    static PlatformInfo Parse(std::span<const uint8_t> table);
};

} // namespace checore
