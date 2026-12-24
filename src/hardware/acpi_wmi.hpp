#pragma once

#include "core/util.hpp"
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

struct IWbemServices;
struct IWbemClassObject;
struct IWbemObjectAccess;

namespace checore {

// Fail-closed system hardware bus mutex guard (never proceeds unlocked on timeout/error)
class BusLockGuard {
public:
    BusLockGuard() = default;
    ~BusLockGuard() { Release(); }
    BusLockGuard(const BusLockGuard&) = delete;
    BusLockGuard& operator=(const BusLockGuard&) = delete;

    bool Acquire(const wchar_t* name, DWORD timeoutMs, std::string& err);
    void Release();
    bool Owned() const { return _owned; }

private:
    UniqueHandle _mutex;
    bool _owned = false;
};

// Dynamic-loaded COM/WMI bridge for Gigabyte BIOS GSA1_ACPIMethod (root\wmi)
// Keeps ole32.dll / oleaut32.dll / wbemprox.dll completely out of the resident daemon's IAT!
class AcpiWmiBridge {
public:
    AcpiWmiBridge() = default;
    ~AcpiWmiBridge();
    AcpiWmiBridge(const AcpiWmiBridge&) = delete;
    AcpiWmiBridge& operator=(const AcpiWmiBridge&) = delete;

    static bool GuardSafeSmbusWriteAddress(uint8_t addr7, std::string& err);

    bool Connect();
    void Disconnect();
    // Releases all WMI COM proxies and calls CoUninitialize on the exact thread that initialized COM
    void ShutdownOnCurrentThread();
    bool IsAvailable() const { return _available.load(std::memory_order_relaxed); }
    std::string LastError() const;

    bool AcquireIsaLock(BusLockGuard& guard, DWORD timeoutMs, std::string& err) const;
    bool AcquireSmbusLock(BusLockGuard& guard, DWORD timeoutMs, std::string& err) const;

    bool GetFwVerString(std::string& out, std::string& err);
    bool ReadLastBootUpTime(std::string& out);

    bool PioRead8(uint16_t port, uint8_t& outData, std::string& err);
    bool PioWrite8(uint16_t port, uint8_t data, std::string& err);

    bool SmbReadByteOk(uint8_t bus, uint8_t addr7, uint8_t cmd, uint8_t& outVal, std::string& err);
    bool SmbWriteByteOk(uint8_t bus, uint8_t addr7, uint8_t cmd, uint8_t data, std::string& err);
    bool SmbWriteWordOk(uint8_t bus, uint8_t addr7, uint8_t cmd, uint16_t data, std::string& err);

private:
    mutable std::mutex _lock;
    std::atomic<bool> _available{false};
    bool _comOwned = false;
    DWORD _comThreadId = 0;
    std::string _lastError;
    std::wstring _instancePath;

    IWbemServices* _svc = nullptr;
    IWbemClassObject* _gsaClass = nullptr;

    struct FastPropSlot {
        LONG handle = 0;
        long cimType = 0;
        bool valid = false;
    };
    struct CachedMethodIn {
        wchar_t* bstrName = nullptr;
        IWbemClassObject* obj = nullptr;
        IWbemObjectAccess* acc = nullptr;
        FastPropSlot pPort, pData, pBus, pAddr, pCmd;
    };

    // Pre-cached BSTRs, reusable method input instances & IWbemObjectAccess handles (zero VARIANT/string-hash per reg I/O!)
    wchar_t* _bstrInstPath = nullptr;
    CachedMethodIn _mPioRead8;
    CachedMethodIn _mPioWrite8;
    CachedMethodIn _mSmbReadByte;
    CachedMethodIn _mSmbWriteByte;
    CachedMethodIn _mSmbWriteWord;
    FastPropSlot _outPioData;
    FastPropSlot _outSmbReadRet;
    FastPropSlot _outSmbWriteByteRet;
    FastPropSlot _outSmbWriteWordRet;
    bool _pioWriteNoOutUnsupported = false;

    bool EnsureConnectedLocked();
    void DisconnectLocked();
    void CacheMethodTemplatesLocked();
    bool ExecCachedLocked(wchar_t* methodBstr, IWbemClassObject* inObj, IWbemClassObject** outObj);
};

} // namespace checore
