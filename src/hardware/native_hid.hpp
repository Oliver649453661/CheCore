#pragma once

#include "core/util.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace checore {

struct HidDeviceInfo {
    std::wstring path;
    uint16_t vendorId = 0;
    uint16_t productId = 0;
    uint16_t usagePage = 0;
    uint16_t usage = 0;
    uint16_t inputReportLength = 0;
    uint16_t outputReportLength = 0;
    uint16_t featureReportLength = 0;
};

namespace hid {
constexpr uint16_t kLogitechVid = 0x046D;
constexpr uint16_t kIteVid = 0x048D;
constexpr uint16_t kCompxVid = 0x3554;
constexpr uint16_t kSinoWealthVid = 0x258A;

std::vector<HidDeviceInfo> EnumerateByVid(uint16_t vid, uint16_t pidFilter = 0);
std::vector<HidDeviceInfo> EnumerateByVidMetadata(uint16_t vid, uint16_t pidFilter = 0);
std::vector<HidDeviceInfo> EnumerateLogitechHidppLongDevices();
std::vector<HidDeviceInfo> EnumerateByVidOverlapped(uint16_t vid, uint16_t pidFilter = 0);

UniqueHandle OpenSync(const std::wstring& devicePath);
UniqueHandle OpenOverlapped(const std::wstring& devicePath);

bool FlushQueue(HANDLE h);
bool SetFeature(HANDLE h, const uint8_t* buf, size_t len);
bool GetFeature(HANDLE h, uint8_t* buf, size_t len);

bool WriteReport(HANDLE h, const uint8_t* report, size_t len, DWORD timeoutMs);
bool ReadReport(HANDLE h, uint8_t* buf, size_t len, DWORD timeoutMs, DWORD* outBytesRead = nullptr);
} // namespace hid

} // namespace checore
