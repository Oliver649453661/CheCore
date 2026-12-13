#include "hardware/platform_info.hpp"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <string_view>
#include <vector>

namespace checore {
namespace {
using Bytes = std::span<const uint8_t>;

// SMBIOS string numbers are one-based and local to the current structure.
std::string_view Field(Bytes record, Bytes strings, size_t offset) {
    if (offset >= record.size() || !record[offset]) return {};
    for (unsigned i = 1; !strings.empty(); ++i) {
        size_t n = std::find(strings.begin(), strings.end(), 0) - strings.begin();
        if (i == record[offset]) {
            std::string_view value(reinterpret_cast<const char*>(strings.data()), n);
            while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
            while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
            return value;
        }
        if (n == strings.size()) break;
        strings = strings.subspan(n + 1);
    }
    return {};
}

unsigned SlotGiB(Bytes slot) {
    // Type 17, size in MiB. Zero denotes an unoccupied slot; do not
    // represent unknown, KiB or fractional capacities as a whole GiB.
    uint32_t mib = slot[12] | (uint32_t(slot[13]) << 8);
    if (mib & 0x8000) return 0;
    if (mib == 0x7fff) {
        if (slot.size() < 32) return 0;
        std::memcpy(&mib, slot.data() + 28, 4);
        mib &= 0x7fffffffu;
    }
    return mib % 1024 ? 0 : mib / 1024;
}

std::string CpuLabel(std::string_view model) {
    if (model.starts_with("AMD ")) model.remove_prefix(4);
    if (auto suffix = model.find("-Core Processor"); suffix != model.npos) {
        if (auto pos = model.rfind(' ', suffix); pos != model.npos) model = model.substr(0, pos);
    }
    if (model.empty() || model.size() > 18 || model == "Unknown" || model == "Default string" ||
        !std::all_of(model.begin(), model.end(), [](unsigned char c) { return c >= 32 && c < 127; }))
        return {};
    return std::string(model);
}
} // namespace

PlatformInfo PlatformInfo::Parse(Bytes table) {
    PlatformInfo result;
    while (table.size() >= 4) {
        const unsigned type = table[0], length = table[1];
        if (type == 127) break;
        if (length < 4 || length > table.size()) return {};
        size_t end = length;
        while (end + 1 < table.size() && (table[end] != 0 || table[end + 1] != 0)) ++end;
        if (end + 1 >= table.size()) return {};
        const auto record = table.first(length), strings = table.subspan(length, end - length);
        if (type == 2) {
            result.aorusIce |= Field(record, strings, 4).starts_with("Gigabyte") &&
                               Field(record, strings, 5) == "B650M AORUS ELITE AX ICE";
        } else if (type == 4 && result.cpuLabel.empty()) {
            result.cpuLabel = CpuLabel(Field(record, strings, 0x10));
        } else if (type == 17 && length >= 14 && (record[12] || record[13])) {
            const bool asgard = length > 0x17 && record[0x12] == 0x22 && Field(record, strings, 0x17) == "Asgard";
            const auto gib = SlotGiB(record);
            if (!result.dimmCount) {
                result.asgardDdr5 = asgard;
                result.moduleGiB = gib;
            } else {
                result.asgardDdr5 &= asgard;
                if (result.moduleGiB != gib) result.moduleGiB = 0;
            }
            ++result.dimmCount;
        }
        table = table.subspan(end + 2);
    }
    return result;
}

PlatformInfo PlatformInfo::Detect() {
    // Kernel32 returns an 8-byte RawSMBIOSData header followed by the table.
    // Never copy serial numbers into snapshots, logs or user configuration.
    constexpr DWORD provider = 0x52534D42; // 'RSMB'
    const UINT size = GetSystemFirmwareTable(provider, 0, nullptr, 0);
    if (size < 8 || size > 4 * 1024 * 1024) return {};
    std::vector<uint8_t> data(size);
    if (GetSystemFirmwareTable(provider, 0, data.data(), size) != size) return {};
    uint32_t length = 0;
    std::memcpy(&length, data.data() + 4, 4);
    if (length > size - 8) return {};
    return Parse(Bytes(data).subspan(8, length));
}

} // namespace checore
