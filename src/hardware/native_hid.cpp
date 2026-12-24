#include "hardware/native_hid.hpp"
#include <windows.h>
extern "C" {
#include <hidsdi.h>
#include <hidpi.h>
}
#include <setupapi.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace checore {
namespace hid {

static inline wchar_t FastAsciiLower(wchar_t c) {
    return (c >= L'A' && c <= L'Z') ? (wchar_t)(c - L'A' + L'a') : c;
}

static bool ContainsAsciiI(const wchar_t* hay, const wchar_t* needle, size_t nLen) {
    if (!hay || !needle || nLen == 0) return false;
    const size_t hLen = std::wcslen(hay);
    if (hLen < nLen) return false;
    const wchar_t first = FastAsciiLower(needle[0]);
    for (size_t i = 0; i + nLen <= hLen; i++) {
        if (FastAsciiLower(hay[i]) != first) continue;
        bool ok = true;
        for (size_t j = 1; j < nLen; j++) {
            if (FastAsciiLower(hay[i + j]) != FastAsciiLower(needle[j])) { ok = false; break; }
        }
        if (ok) return true;
    }
    return false;
}

// Thread-local manual-reset Win32 Event: eliminates 50+ CreateEventW/CloseHandle kernel calls per HID++ poll!
struct ThreadHidEvent {
    HANDLE h = nullptr;
    HANDLE Get() {
        if (!h) h = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (h) ResetEvent(h);
        return h;
    }
    ~ThreadHidEvent() {
        if (h) { CloseHandle(h); h = nullptr; }
    }
};

static HANDLE GetThreadOverlappedEvent() {
    thread_local ThreadHidEvent tlsEv;
    return tlsEv.Get();
}

UniqueHandle OpenSync(const std::wstring& devicePath) {
    HANDLE h = CreateFileW(devicePath.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return UniqueHandle{};
    return UniqueHandle(h);
}

UniqueHandle OpenOverlapped(const std::wstring& devicePath) {
    HANDLE h = CreateFileW(devicePath.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE) return UniqueHandle{};
    return UniqueHandle(h);
}

static UniqueHandle OpenMetadata(const std::wstring& devicePath) {
    HANDLE h = CreateFileW(devicePath.c_str(), 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return UniqueHandle{};
    return UniqueHandle(h);
}

static std::vector<HidDeviceInfo> EnumerateInternal(uint16_t vid, int openMode, uint16_t pidFilter = 0) {
    std::vector<HidDeviceInfo> results;
    GUID hidGuid = {};
    HidD_GetHidGuid(&hidGuid);

    HDEVINFO devInfo = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) return results;

    wchar_t vidToken[16];
    const int tokLen = std::swprintf(vidToken, 16, L"vid_%04x", vid);
    wchar_t pidToken[16];
    const int pidTokLen = pidFilter ? std::swprintf(pidToken, 16, L"pid_%04x", pidFilter) : 0;

    alignas(SP_DEVICE_INTERFACE_DETAIL_DATA_W) uint8_t stackBuf[1024];
    std::vector<uint8_t> heapBuf;

    SP_DEVICE_INTERFACE_DATA iface = {};
    iface.cbSize = sizeof(iface);
    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devInfo, nullptr, &hidGuid, idx, &iface); idx++) {
        // Most paths fit in the stack buffer. Avoid asking SetupAPI for the
        // size of every device when only an unusually long path needs a retry.
        DWORD reqSize = 0;
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(stackBuf);
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailW(devInfo, &iface, detail, sizeof(stackBuf), &reqSize, nullptr)) {
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || reqSize <= sizeof(stackBuf) || reqSize > 16384)
                continue;
            heapBuf.resize(reqSize);
            detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(heapBuf.data());
            detail->cbSize = sizeof(*detail);
            if (!SetupDiGetDeviceInterfaceDetailW(devInfo, &iface, detail, reqSize, nullptr, nullptr)) continue;
        }

        if (!ContainsAsciiI(detail->DevicePath, vidToken, (size_t)tokLen)) continue;
        if (pidFilter && !ContainsAsciiI(detail->DevicePath, pidToken, (size_t)pidTokLen)) continue;

        std::wstring path(detail->DevicePath);
        UniqueHandle h = openMode == 2 ? OpenMetadata(path)
                       : openMode == 1 ? OpenOverlapped(path)
                                       : OpenSync(path);
        if (!h.Valid()) continue;

        HIDD_ATTRIBUTES attrs = {};
        attrs.Size = sizeof(attrs);
        if (!HidD_GetAttributes(h.Get(), &attrs) || attrs.VendorID != vid ||
            (pidFilter && attrs.ProductID != pidFilter))
            continue;

        PHIDP_PREPARSED_DATA ppd = nullptr;
        if (!HidD_GetPreparsedData(h.Get(), &ppd) || !ppd) continue;
        HIDP_CAPS caps = {};
        NTSTATUS st = HidP_GetCaps(ppd, &caps);
        HidD_FreePreparsedData(ppd);
        if (st != HIDP_STATUS_SUCCESS) continue;

        HidDeviceInfo info;
        info.path = std::move(path);
        info.vendorId = attrs.VendorID;
        info.productId = attrs.ProductID;
        info.usagePage = caps.UsagePage;
        info.usage = caps.Usage;
        info.inputReportLength = caps.InputReportByteLength;
        info.outputReportLength = caps.OutputReportByteLength;
        info.featureReportLength = caps.FeatureReportByteLength;
        results.push_back(std::move(info));
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    return results;
}

std::vector<HidDeviceInfo> EnumerateByVid(uint16_t vid, uint16_t pidFilter) {
    return EnumerateInternal(vid, 0, pidFilter);
}

std::vector<HidDeviceInfo> EnumerateByVidMetadata(uint16_t vid, uint16_t pidFilter) {
    return EnumerateInternal(vid, 2, pidFilter);
}

std::vector<HidDeviceInfo> EnumerateByVidOverlapped(uint16_t vid, uint16_t pidFilter) {
    return EnumerateInternal(vid, 1, pidFilter);
}

std::vector<HidDeviceInfo> EnumerateLogitechHidppLongDevices() {
    auto all = EnumerateInternal(kLogitechVid, 1);
    std::vector<HidDeviceInfo> out;
    for (auto& d : all) {
        if (d.usagePage == 0xFF00 && d.inputReportLength == 20 && d.outputReportLength == 20)
            out.push_back(std::move(d));
    }
    return out;
}

bool FlushQueue(HANDLE h) {
    if (!h || h == INVALID_HANDLE_VALUE) return false;
    return HidD_FlushQueue(h) != FALSE;
}

bool SetFeature(HANDLE h, const uint8_t* buf, size_t len) {
    if (!h || h == INVALID_HANDLE_VALUE || !buf || len == 0) return false;
    return HidD_SetFeature(h, const_cast<uint8_t*>(buf), (ULONG)len) != FALSE;
}

bool GetFeature(HANDLE h, uint8_t* buf, size_t len) {
    if (!h || h == INVALID_HANDLE_VALUE || !buf || len == 0) return false;
    return HidD_GetFeature(h, buf, (ULONG)len) != FALSE;
}

bool WriteReport(HANDLE h, const uint8_t* report, size_t len, DWORD timeoutMs) {
    if (!h || h == INVALID_HANDLE_VALUE || !report || len == 0) return false;
    HANDLE ev = GetThreadOverlappedEvent();
    if (!ev) return false;
    OVERLAPPED ov = {};
    ov.hEvent = ev;
    DWORD written = 0;
    if (!WriteFile(h, report, (DWORD)len, &written, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(ev, timeoutMs) != WAIT_OBJECT_0) {
            CancelIoEx(h, &ov);
            GetOverlappedResult(h, &ov, &written, TRUE);
            return false;
        }
        if (!GetOverlappedResult(h, &ov, &written, FALSE)) return false;
    }
    return written == (DWORD)len;
}

bool ReadReport(HANDLE h, uint8_t* buf, size_t len, DWORD timeoutMs, DWORD* outBytesRead) {
    if (outBytesRead) *outBytesRead = 0;
    if (!h || h == INVALID_HANDLE_VALUE || !buf || len == 0) return false;
    HANDLE ev = GetThreadOverlappedEvent();
    if (!ev) return false;
    OVERLAPPED ov = {};
    ov.hEvent = ev;
    DWORD rd = 0;
    if (!ReadFile(h, buf, (DWORD)len, &rd, &ov)) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(ev, timeoutMs) != WAIT_OBJECT_0) {
            CancelIoEx(h, &ov);
            GetOverlappedResult(h, &ov, &rd, TRUE);
            return false;
        }
        if (!GetOverlappedResult(h, &ov, &rd, FALSE)) return false;
    }
    if (outBytesRead) *outBytesRead = rd;
    return rd > 0;
}

} // namespace hid
} // namespace checore
