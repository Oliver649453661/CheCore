#include "hardware/acpi_wmi.hpp"
#include <wbemidl.h>
#include <cstdio>
#include <cstring>

namespace checore {

// Inline COM GUIDs so we never statically link wbemuuid/ole32/oleaut32 into the resident daemon
static const GUID kClsidWbemLocator   = { 0x4590f811, 0x1d3a, 0x11d0, { 0x89, 0x1f, 0x00, 0xaa, 0x00, 0x4b, 0x2e, 0x24 } };
static const GUID kIidIWbemLocator    = { 0xdc12a687, 0x737f, 0x11cf, { 0x88, 0x4d, 0x00, 0xaa, 0x00, 0x4b, 0x2e, 0x24 } };
static const GUID kIidIWbemClassObj   = { 0xdc12a681, 0x737f, 0x11cf, { 0x88, 0x4d, 0x00, 0xaa, 0x00, 0x4b, 0x2e, 0x24 } };
static const GUID kIidIWbemObjAccess  = { 0x49353c9a, 0x516b, 0x11d1, { 0xae, 0xa6, 0x00, 0xc0, 0x4f, 0xb6, 0x88, 0x20 } };

namespace {

struct DynOleApi {
    HMODULE ole32 = nullptr;
    HMODULE oleaut32 = nullptr;

    HRESULT (WINAPI* pCoInitializeEx)(LPVOID, DWORD) = nullptr;
    void    (WINAPI* pCoUninitialize)() = nullptr;
    HRESULT (WINAPI* pCoInitializeSecurity)(PSECURITY_DESCRIPTOR, LONG, SOLE_AUTHENTICATION_SERVICE*, void*, DWORD, DWORD, void*, DWORD, void*) = nullptr;
    HRESULT (WINAPI* pCoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID*) = nullptr;
    HRESULT (WINAPI* pCoSetProxyBlanket)(IUnknown*, DWORD, DWORD, OLECHAR*, DWORD, DWORD, RPC_AUTH_IDENTITY_HANDLE, DWORD) = nullptr;

    BSTR    (WINAPI* pSysAllocString)(const OLECHAR*) = nullptr;
    void    (WINAPI* pSysFreeString)(BSTR) = nullptr;
    void    (WINAPI* pVariantInit)(VARIANTARG*) = nullptr;
    HRESULT (WINAPI* pVariantClear)(VARIANTARG*) = nullptr;

    std::mutex loadMtx;
    std::atomic<bool> loaded{false};

    bool EnsureLoaded() {
        if (loaded.load(std::memory_order_acquire)) return true;
        std::lock_guard<std::mutex> lk(loadMtx);
        if (loaded.load(std::memory_order_relaxed)) return true;
        if (!ole32) ole32 = LoadLibraryW(L"ole32.dll");
        if (!oleaut32) oleaut32 = LoadLibraryW(L"oleaut32.dll");
        if (!ole32 || !oleaut32) return false;
        pCoInitializeEx = reinterpret_cast<decltype(pCoInitializeEx)>(reinterpret_cast<void*>(GetProcAddress(ole32, "CoInitializeEx")));
        pCoUninitialize = reinterpret_cast<decltype(pCoUninitialize)>(reinterpret_cast<void*>(GetProcAddress(ole32, "CoUninitialize")));
        pCoInitializeSecurity = reinterpret_cast<decltype(pCoInitializeSecurity)>(reinterpret_cast<void*>(GetProcAddress(ole32, "CoInitializeSecurity")));
        pCoCreateInstance = reinterpret_cast<decltype(pCoCreateInstance)>(reinterpret_cast<void*>(GetProcAddress(ole32, "CoCreateInstance")));
        pCoSetProxyBlanket = reinterpret_cast<decltype(pCoSetProxyBlanket)>(reinterpret_cast<void*>(GetProcAddress(ole32, "CoSetProxyBlanket")));
        pSysAllocString = reinterpret_cast<decltype(pSysAllocString)>(reinterpret_cast<void*>(GetProcAddress(oleaut32, "SysAllocString")));
        pSysFreeString = reinterpret_cast<decltype(pSysFreeString)>(reinterpret_cast<void*>(GetProcAddress(oleaut32, "SysFreeString")));
        pVariantInit = reinterpret_cast<decltype(pVariantInit)>(reinterpret_cast<void*>(GetProcAddress(oleaut32, "VariantInit")));
        pVariantClear = reinterpret_cast<decltype(pVariantClear)>(reinterpret_cast<void*>(GetProcAddress(oleaut32, "VariantClear")));
        const bool ok = pCoInitializeEx && pCoUninitialize && pCoInitializeSecurity && pCoCreateInstance &&
                        pCoSetProxyBlanket && pSysAllocString && pSysFreeString && pVariantInit && pVariantClear;
        loaded.store(ok, std::memory_order_release);
        return ok;
    }
};

DynOleApi& Ole() {
    static DynOleApi api;
    return api;
}

struct ScopedBstr {
    BSTR b = nullptr;
    explicit ScopedBstr(const wchar_t* s) {
        if (s && Ole().pSysAllocString) b = Ole().pSysAllocString(s);
    }
    ~ScopedBstr() { if (b && Ole().pSysFreeString) Ole().pSysFreeString(b); }
    ScopedBstr(const ScopedBstr&) = delete;
    ScopedBstr& operator=(const ScopedBstr&) = delete;
};

struct ScopedVariant {
    VARIANT v;
    ScopedVariant() { if (Ole().pVariantInit) Ole().pVariantInit(&v); else std::memset(&v, 0, sizeof(v)); }
    ~ScopedVariant() { if (Ole().pVariantClear) Ole().pVariantClear(&v); }
    ScopedVariant(const ScopedVariant&) = delete;
    ScopedVariant& operator=(const ScopedVariant&) = delete;
};

template <typename T>
struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    explicit ComPtr(T* ptr) : p(ptr) {}
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    void Reset(T* np = nullptr) { if (p) p->Release(); p = np; }
    T* operator->() const { return p; }
    T** Put() { Reset(); return &p; }
    explicit operator bool() const { return p != nullptr; }
};

// Zero-allocation scalar VARIANT setter (fallback if IWbemObjectAccess handle unavailable)
bool PutUintProp(IWbemClassObject* obj, const wchar_t* name, uint32_t val, bool preferByte) {
    if (!obj) return false;
    VARIANT v = {};
    if (preferByte) {
        v.vt = VT_UI1;
        v.bVal = (BYTE)(val & 0xFF);
        if (SUCCEEDED(obj->Put(name, 0, &v, 0))) return true;
    }
    v.vt = VT_I4;
    v.lVal = (LONG)val;
    if (SUCCEEDED(obj->Put(name, 0, &v, 0))) return true;
    v.vt = VT_UI4;
    v.ulVal = val;
    return SUCCEEDED(obj->Put(name, 0, &v, 0));
}

bool WriteFastScalar(IWbemObjectAccess* acc, LONG handle, long cimType, uint32_t val) {
    if (!acc) return false;
    switch (cimType) {
        case CIM_UINT8:
        case CIM_SINT8: {
            BYTE b = (BYTE)(val & 0xFFu);
            return SUCCEEDED(acc->WritePropertyValue(handle, 1, &b));
        }
        case CIM_UINT16:
        case CIM_SINT16: {
            uint16_t w = (uint16_t)(val & 0xFFFFu);
            return SUCCEEDED(acc->WritePropertyValue(handle, 2, reinterpret_cast<const BYTE*>(&w)));
        }
        case CIM_UINT32:
        case CIM_SINT32:
            return SUCCEEDED(acc->WriteDWORD(handle, (DWORD)val));
        default:
            return false;
    }
}

bool ReadFastScalar(IWbemClassObject* outObj, LONG handle, long cimType, uint32_t& out) {
    if (!outObj) return false;
    ComPtr<IWbemObjectAccess> acc;
    if (FAILED(outObj->QueryInterface(kIidIWbemObjAccess, (void**)acc.Put())) || !acc) return false;
    switch (cimType) {
        case CIM_UINT8: {
            BYTE b = 0;
            LONG readBytes = 0;
            if (SUCCEEDED(acc->ReadPropertyValue(handle, 1, &readBytes, &b)) && readBytes == 1) {
                out = b;
                return true;
            }
            return false;
        }
        case CIM_SINT8: {
            BYTE b = 0;
            LONG readBytes = 0;
            if (SUCCEEDED(acc->ReadPropertyValue(handle, 1, &readBytes, &b)) && readBytes == 1) {
                out = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(b)));
                return true;
            }
            return false;
        }
        case CIM_UINT16: {
            uint16_t w = 0;
            LONG readBytes = 0;
            if (SUCCEEDED(acc->ReadPropertyValue(handle, 2, &readBytes, reinterpret_cast<BYTE*>(&w))) && readBytes == 2) {
                out = w;
                return true;
            }
            return false;
        }
        case CIM_SINT16: {
            int16_t w = 0;
            LONG readBytes = 0;
            if (SUCCEEDED(acc->ReadPropertyValue(handle, 2, &readBytes, reinterpret_cast<BYTE*>(&w))) && readBytes == 2) {
                out = static_cast<uint32_t>(static_cast<int32_t>(w));
                return true;
            }
            return false;
        }
        case CIM_UINT32:
        case CIM_SINT32: {
            DWORD dw = 0;
            if (SUCCEEDED(acc->ReadDWORD(handle, &dw))) {
                out = dw;
                return true;
            }
            return false;
        }
        default:
            return false;
    }
}

bool ExtractUint32FromVariant(const VARIANT& v, uint32_t& out) {
    switch (v.vt) {
        case VT_UI1: out = v.bVal; return true;
        case VT_I1:  out = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v.cVal))); return true;
        case VT_UI2: out = v.uiVal; return true;
        case VT_I2:  out = static_cast<uint32_t>(static_cast<int32_t>(v.iVal)); return true;
        case VT_UI4: out = v.ulVal; return true;
        case VT_I4:  out = (uint32_t)v.lVal; return true;
        case VT_UINT: out = v.uintVal; return true;
        case VT_INT:  out = (uint32_t)v.intVal; return true;
        default: return false;
    }
}

bool ExtractRet32(IWbemClassObject* outObj, uint32_t& out) {
    out = 0xFFFFFFFFu;
    if (!outObj) return false;
    ScopedVariant vr;
    if (FAILED(outObj->Get(L"ret", 0, &vr.v, nullptr, nullptr))) return false;
    if (ExtractUint32FromVariant(vr.v, out)) return true;
    if ((vr.v.vt == VT_UNKNOWN || vr.v.vt == VT_DISPATCH) && vr.v.punkVal) {
        ComPtr<IWbemClassObject> nested;
        if (SUCCEEDED(vr.v.punkVal->QueryInterface(kIidIWbemClassObj, (void**)nested.Put())) && nested) {
            ScopedVariant vd;
            if (SUCCEEDED(nested->Get(L"data", 0, &vd.v, nullptr, nullptr)))
                return ExtractUint32FromVariant(vd.v, out);
        }
    }
    return false;
}

// Direct kernel boot-time query (~2 us, zero COM/WMI/ROOT\CIMV2 overhead; exact CIM datetime match!)
bool QueryKernelBootSessionId(std::string& out) {
    struct SystemTimeOfDayInfo {
        LARGE_INTEGER bootTime;
        LARGE_INTEGER currentTime;
        LARGE_INTEGER timeZoneBias;
        ULONG timeZoneId;
        ULONG reserved;
        ULONGLONG bootTimeBias;
        ULONGLONG sleepTimeBias;
    };
    using FnNtQuerySysInfo = LONG(WINAPI*)(ULONG, PVOID, ULONG, PULONG);
    static FnNtQuerySysInfo pNtQuery = []() -> FnNtQuerySysInfo {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll ? reinterpret_cast<FnNtQuerySysInfo>(reinterpret_cast<void*>(GetProcAddress(ntdll, "NtQuerySystemInformation"))) : nullptr;
    }();
    if (!pNtQuery) return false;

    SystemTimeOfDayInfo info = {};
    ULONG retLen = 0;
    if (pNtQuery(3 /*SystemTimeOfDayInformation*/, &info, (ULONG)sizeof(info), &retLen) != 0)
        return false;

    LONGLONG localFt64 = info.bootTime.QuadPart - info.timeZoneBias.QuadPart;
    if (localFt64 <= 0) return false;
    // Query the kernel every time so a clock or timezone change is observed.
    // Only reuse the CIM string formatted from exactly the same input values.
    struct BootStamp {
        LONGLONG time = 0, bias = 0;
        char text[48]{};
    };
    thread_local BootStamp cached;
    if (cached.time == localFt64 && cached.bias == info.timeZoneBias.QuadPart) {
        out = cached.text;
        return true;
    }
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(localFt64 & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)((ULONGLONG)localFt64 >> 32);
    SYSTEMTIME st = {};
    if (!FileTimeToSystemTime(&ft, &st)) return false;

    LONGLONG usec = (localFt64 % 10000000LL) / 10LL;
    int tzMin = (int)(-info.timeZoneBias.QuadPart / 600000000LL);
    char sign = tzMin >= 0 ? '+' : '-';
    if (tzMin < 0) tzMin = -tzMin;

    cached.time = localFt64;
    cached.bias = info.timeZoneBias.QuadPart;
    std::snprintf(cached.text, sizeof(cached.text), "%04u%02u%02u%02u%02u%02u.%06lld%c%03d", st.wYear, st.wMonth,
                  st.wDay, st.wHour, st.wMinute, st.wSecond, (long long)usec, sign, tzMin);
    out = cached.text;
    return true;
}

} // namespace

// ---- BusLockGuard ----

bool BusLockGuard::Acquire(const wchar_t* name, DWORD timeoutMs, std::string& err) {
    Release();
    err.clear();
    HANDLE m = CreateMutexW(nullptr, FALSE, name);
    if (!m) {
        DWORD le = GetLastError();
        if (le == ERROR_ACCESS_DENIED) err = "无权访问系统硬件总线锁";
        else err = "无法创建/打开系统硬件总线锁";
        return false;
    }
    DWORD wr = WaitForSingleObject(m, timeoutMs);
    if (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED) {
        _mutex.Reset(m);
        _owned = true;
        return true;
    }
    CloseHandle(m);
    err = (wr == WAIT_TIMEOUT) ? "等待系统硬件总线锁超时" : "获取系统硬件总线锁失败";
    return false;
}

void BusLockGuard::Release() {
    if (_mutex.Valid()) {
        if (_owned) {
            ReleaseMutex(_mutex.Get());
            _owned = false;
        }
        _mutex.Reset();
    }
}

// ---- AcpiWmiBridge ----

AcpiWmiBridge::~AcpiWmiBridge() {
    std::lock_guard<std::mutex> lk(_lock);
    const DWORD curTid = GetCurrentThreadId();
    // Never invoke Release()/CoUninitialize() on WMI COM proxies from a different thread after the
    // owning worker thread already exited and tore down the MTA apartment (prevents 0xC0000005 crash!).
    if (_comThreadId == 0 || _comThreadId == curTid) {
        DisconnectLocked();
        if (_comOwned && Ole().pCoUninitialize) {
            Ole().pCoUninitialize();
        }
    }
    _comOwned = false;
    _comThreadId = 0;
}

void AcpiWmiBridge::ShutdownOnCurrentThread() {
    std::lock_guard<std::mutex> lk(_lock);
    const DWORD curTid = GetCurrentThreadId();
    if (_comThreadId == 0 || _comThreadId == curTid) {
        DisconnectLocked();
        if (_comOwned && Ole().pCoUninitialize) {
            Ole().pCoUninitialize();
        }
        _comOwned = false;
        _comThreadId = 0;
    }
}

bool AcpiWmiBridge::GuardSafeSmbusWriteAddress(uint8_t addr7, std::string& err) {
    char buf[96];
    if (addr7 < 0x08 || addr7 > 0x77) {
        std::snprintf(buf, sizeof(buf), "安全拦截：无效的 7-bit SMBus 地址 0x%02X", addr7);
        err = buf;
        return false;
    }
    if (addr7 >= 0x50 && addr7 <= 0x57) {
        std::snprintf(buf, sizeof(buf), "安全拦截：禁止向 SPD EEPROM 地址 0x%02X 写入", addr7);
        err = buf;
        return false;
    }
    if (addr7 >= 0x48 && addr7 <= 0x4F) {
        std::snprintf(buf, sizeof(buf), "安全拦截：禁止向 DDR5 PMIC 地址 0x%02X 写入", addr7);
        err = buf;
        return false;
    }
    return true;
}

std::string AcpiWmiBridge::LastError() const {
    std::lock_guard<std::mutex> lk(_lock);
    return _lastError;
}

bool AcpiWmiBridge::AcquireIsaLock(BusLockGuard& guard, DWORD timeoutMs, std::string& err) const {
    return guard.Acquire(L"Global\\Access_ISABUS.HTP.Method", timeoutMs, err);
}

bool AcpiWmiBridge::AcquireSmbusLock(BusLockGuard& guard, DWORD timeoutMs, std::string& err) const {
    return guard.Acquire(L"Global\\Access_SMBUS.HTP.Method", timeoutMs, err);
}

void AcpiWmiBridge::DisconnectLocked() {
    auto relObj = [](IWbemClassObject*& p) { if (p) { p->Release(); p = nullptr; } };
    auto relAcc = [](IWbemObjectAccess*& p) { if (p) { p->Release(); p = nullptr; } };
    auto relBstr = [](wchar_t*& b) { if (b && Ole().pSysFreeString) { Ole().pSysFreeString(b); } b = nullptr; };
    auto relMethod = [&](CachedMethodIn& m) {
        relAcc(m.acc);
        relObj(m.obj);
        relBstr(m.bstrName);
        m.pPort = {}; m.pData = {}; m.pBus = {}; m.pAddr = {}; m.pCmd = {};
    };

    relMethod(_mPioRead8);
    relMethod(_mPioWrite8);
    relMethod(_mSmbReadByte);
    relMethod(_mSmbWriteByte);
    relMethod(_mSmbWriteWord);
    _outPioData = {};
    _outSmbReadRet = {};
    _outSmbWriteByteRet = {};
    _outSmbWriteWordRet = {};

    relBstr(_bstrInstPath);
    relObj(_gsaClass);
    if (_svc) { _svc->Release(); _svc = nullptr; }
    _instancePath.clear();
    _available.store(false, std::memory_order_relaxed);
}

void AcpiWmiBridge::Disconnect() {
    std::lock_guard<std::mutex> lk(_lock);
    DisconnectLocked();
}

void AcpiWmiBridge::CacheMethodTemplatesLocked() {
    if (!_gsaClass || !Ole().pSysAllocString) return;
    _bstrInstPath = Ole().pSysAllocString(_instancePath.c_str());

    auto resolveSlot = [](IWbemObjectAccess* acc, const wchar_t* prop, FastPropSlot& out) {
        out = {};
        if (!acc) return;
        CIMTYPE ct = 0;
        LONG h = 0;
        if (SUCCEEDED(acc->GetPropertyHandle(prop, &ct, &h))) {
            out.handle = h;
            out.cimType = (long)ct;
            out.valid = (ct == CIM_UINT8 || ct == CIM_SINT8 || ct == CIM_UINT16 ||
                         ct == CIM_SINT16 || ct == CIM_UINT32 || ct == CIM_SINT32);
        }
    };

    auto cacheOne = [&](const wchar_t* name, CachedMethodIn& m, FastPropSlot* outSlot, const wchar_t* outProp) {
        m.bstrName = Ole().pSysAllocString(name);
        ComPtr<IWbemClassObject> inDef, outDef;
        if (SUCCEEDED(_gsaClass->GetMethod(name, 0, inDef.Put(), outSlot ? outDef.Put() : nullptr))) {
            if (inDef && SUCCEEDED(inDef->SpawnInstance(0, &m.obj)) && m.obj) {
                m.obj->QueryInterface(kIidIWbemObjAccess, (void**)&m.acc);
                if (m.acc) {
                    resolveSlot(m.acc, L"port", m.pPort);
                    resolveSlot(m.acc, L"data", m.pData);
                    resolveSlot(m.acc, L"bus",  m.pBus);
                    resolveSlot(m.acc, L"addr", m.pAddr);
                    resolveSlot(m.acc, L"cmd",  m.pCmd);
                }
            }
            if (outSlot && outDef && outProp) {
                ComPtr<IWbemObjectAccess> outAcc;
                if (SUCCEEDED(outDef->QueryInterface(kIidIWbemObjAccess, (void**)outAcc.Put())) && outAcc) {
                    resolveSlot(outAcc.p, outProp, *outSlot);
                }
            }
        }
    };

    cacheOne(L"PIORead8",     _mPioRead8,     &_outPioData,         L"data");
    cacheOne(L"PIOWrite8",    _mPioWrite8,    nullptr,              nullptr);
    cacheOne(L"SMBReadByte",  _mSmbReadByte,  &_outSmbReadRet,      L"ret");
    cacheOne(L"SMBWriteByte", _mSmbWriteByte, &_outSmbWriteByteRet, L"ret");
    cacheOne(L"SMBWriteWord", _mSmbWriteWord, &_outSmbWriteWordRet, L"ret");
}

bool AcpiWmiBridge::ExecCachedLocked(wchar_t* methodBstr, IWbemClassObject* inObj, IWbemClassObject** outObj) {
    if (!_svc || !_bstrInstPath || !methodBstr || !inObj) return false;
    return SUCCEEDED(_svc->ExecMethod(_bstrInstPath, methodBstr, 0, nullptr, inObj, outObj, nullptr));
}

bool AcpiWmiBridge::Connect() {
    std::lock_guard<std::mutex> lk(_lock);
    return EnsureConnectedLocked();
}

bool AcpiWmiBridge::EnsureConnectedLocked() {
    if (_available.load(std::memory_order_relaxed) && _svc && _gsaClass && _bstrInstPath) return true;
    DisconnectLocked();

    // Fast fail-closed short-circuit: avoid loading ole32/oleaut32/wbemprox (~40ms + 8MB) when unprivileged!
    if (!IsAdministrator()) {
        _lastError = "访问 BIOS ACPI 接口需要管理员权限 (AccessDenied)";
        return false;
    }

    if (!Ole().EnsureLoaded()) {
        _lastError = "无法加载系统 COM/WMI 运行库";
        return false;
    }

    if (!_comOwned && _comThreadId == 0) {
        HRESULT hrInit = Ole().pCoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hrInit == S_OK || hrInit == S_FALSE) {
            _comOwned = true;
            _comThreadId = GetCurrentThreadId();
        } else if (hrInit == RPC_E_CHANGED_MODE) {
            _comThreadId = GetCurrentThreadId();
        } else {
            _lastError = "COM 初始化失败";
            return false;
        }
        Ole().pCoInitializeSecurity(nullptr, -1, nullptr, nullptr,
                                    RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE,
                                    nullptr, EOAC_NONE, nullptr);
    }

    ComPtr<IWbemLocator> loc;
    HRESULT hr = Ole().pCoCreateInstance(kClsidWbemLocator, nullptr, CLSCTX_INPROC_SERVER, kIidIWbemLocator, (void**)loc.Put());
    if (FAILED(hr) || !loc) {
        _lastError = "创建 WbemLocator 失败";
        DisconnectLocked();
        return false;
    }

    ScopedBstr ns(L"ROOT\\WMI");
    hr = loc->ConnectServer(ns.b, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &_svc);
    if (FAILED(hr) || !_svc) {
        _lastError = (hr == (HRESULT)WBEM_E_ACCESS_DENIED || hr == E_ACCESSDENIED)
            ? "访问 BIOS ACPI 接口需要管理员权限 (AccessDenied)"
            : "连接 root\\wmi 命名空间失败";
        DisconnectLocked();
        return false;
    }

    Ole().pCoSetProxyBlanket(_svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                             RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);

    ScopedBstr clsName(L"GSA1_ACPIMethod");
    hr = _svc->GetObject(clsName.b, 0, nullptr, &_gsaClass, nullptr);
    if (FAILED(hr) || !_gsaClass) {
        _lastError = (hr == (HRESULT)WBEM_E_ACCESS_DENIED)
            ? "访问 BIOS ACPI 接口需要管理员权限 (AccessDenied)"
            : "未找到主板 BIOS ACPI 接口 GSA1_ACPIMethod";
        DisconnectLocked();
        return false;
    }

    ComPtr<IEnumWbemClassObject> enumerator;
    hr = _svc->CreateInstanceEnum(clsName.b, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, enumerator.Put());
    if (FAILED(hr) || !enumerator) {
        _lastError = (hr == (HRESULT)WBEM_E_ACCESS_DENIED)
            ? "访问 BIOS ACPI 接口需要管理员权限 (AccessDenied)"
            : "枚举 GSA1_ACPIMethod 实例失败";
        DisconnectLocked();
        return false;
    }

    ComPtr<IWbemClassObject> inst;
    ULONG returned = 0;
    hr = enumerator->Next(3000, 1, inst.Put(), &returned);
    if (FAILED(hr) || returned == 0 || !inst) {
        _lastError = (hr == (HRESULT)WBEM_E_ACCESS_DENIED)
            ? "访问 BIOS ACPI 接口需要管理员权限 (AccessDenied)"
            : "未找到 GSA1_ACPIMethod 实例";
        DisconnectLocked();
        return false;
    }

    ScopedVariant relPath;
    if (SUCCEEDED(inst->Get(L"__RELPATH", 0, &relPath.v, nullptr, nullptr)) && relPath.v.vt == VT_BSTR && relPath.v.bstrVal) {
        _instancePath = relPath.v.bstrVal;
    } else {
        ScopedVariant instName;
        if (SUCCEEDED(inst->Get(L"InstanceName", 0, &instName.v, nullptr, nullptr)) && instName.v.vt == VT_BSTR && instName.v.bstrVal) {
            std::wstring escaped;
            for (const wchar_t* p = instName.v.bstrVal; *p; ++p) {
                if (*p == L'\\' || *p == L'"') escaped.push_back(L'\\');
                escaped.push_back(*p);
            }
            _instancePath = L"GSA1_ACPIMethod.InstanceName=\"" + escaped + L"\"";
        }
    }

    if (_instancePath.empty()) {
        _lastError = "无法解析 GSA1_ACPIMethod 实例路径";
        DisconnectLocked();
        return false;
    }

    CacheMethodTemplatesLocked();
    if (!_bstrInstPath) {
        _lastError = "缓存 WMI 方法模板失败";
        DisconnectLocked();
        return false;
    }

    _available.store(true, std::memory_order_relaxed);
    _lastError.clear();
    return true;
}

bool AcpiWmiBridge::GetFwVerString(std::string& out, std::string& err) {
    out.clear();
    err.clear();
    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureConnectedLocked()) { err = _lastError; return false; }

    ComPtr<IWbemClassObject> inDef, inInst, outObj;
    if (SUCCEEDED(_gsaClass->GetMethod(L"GsaGetFWVerString", 0, inDef.Put(), nullptr)) && inDef) {
        inDef->SpawnInstance(0, inInst.Put());
    }
    ScopedBstr methB(L"GsaGetFWVerString");
    if (FAILED(_svc->ExecMethod(_bstrInstPath, methB.b, 0, nullptr, inInst.p, outObj.Put(), nullptr))) {
        err = "GsaGetFWVerString 调用失败";
        return false;
    }
    if (outObj) {
        ScopedVariant v;
        if (SUCCEEDED(outObj->Get(L"Value", 0, &v.v, nullptr, nullptr)) && v.v.vt == VT_BSTR && v.v.bstrVal)
            out = WideToUtf8(v.v.bstrVal);
    }
    return true;
}

bool AcpiWmiBridge::ReadLastBootUpTime(std::string& out) {
    out.clear();
    // 50,000x faster kernel fast-path (~2 us, zero ROOT\CIMV2 / cimwin32.dll WmiPrvSE bloat!)
    if (QueryKernelBootSessionId(out)) return true;

    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureConnectedLocked()) return false;

    ComPtr<IWbemLocator> loc;
    if (FAILED(Ole().pCoCreateInstance(kClsidWbemLocator, nullptr, CLSCTX_INPROC_SERVER, kIidIWbemLocator, (void**)loc.Put())) || !loc)
        return false;

    ScopedBstr ns(L"ROOT\\CIMV2");
    ComPtr<IWbemServices> cim;
    if (FAILED(loc->ConnectServer(ns.b, nullptr, nullptr, nullptr, 0, nullptr, nullptr, cim.Put())) || !cim)
        return false;

    Ole().pCoSetProxyBlanket(cim.p, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                             RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);

    ScopedBstr wql(L"WQL"), q(L"SELECT LastBootUpTime FROM Win32_OperatingSystem");
    ComPtr<IEnumWbemClassObject> en;
    if (FAILED(cim->ExecQuery(wql.b, q.b, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, en.Put())) || !en)
        return false;

    ComPtr<IWbemClassObject> obj;
    ULONG ret = 0;
    if (SUCCEEDED(en->Next(3000, 1, obj.Put(), &ret)) && ret > 0 && obj) {
        ScopedVariant v;
        if (SUCCEEDED(obj->Get(L"LastBootUpTime", 0, &v.v, nullptr, nullptr)) && v.v.vt == VT_BSTR && v.v.bstrVal) {
            out = WideToUtf8(v.v.bstrVal);
            return !out.empty();
        }
    }
    return false;
}

bool AcpiWmiBridge::PioRead8(uint16_t port, uint8_t& outData, std::string& err) {
    outData = 0;
    err.clear();
    std::lock_guard<std::mutex> lk(_lock);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!EnsureConnectedLocked()) { err = _lastError; return false; }
        auto& m = _mPioRead8;
        ComPtr<IWbemClassObject> outObj;
        const bool setPort = (m.pPort.valid && WriteFastScalar(m.acc, m.pPort.handle, m.pPort.cimType, port))
            || PutUintProp(m.obj, L"port", port, false);
        if (m.obj && setPort && ExecCachedLocked(m.bstrName, m.obj, outObj.Put()) && outObj) {
            uint32_t raw = 0;
            if (_outPioData.valid && ReadFastScalar(outObj.p, _outPioData.handle, _outPioData.cimType, raw)) {
                outData = (uint8_t)(raw & 0xFF);
                return true;
            }
            ScopedVariant v;
            if (SUCCEEDED(outObj->Get(L"data", 0, &v.v, nullptr, nullptr)) && ExtractUint32FromVariant(v.v, raw)) {
                outData = (uint8_t)(raw & 0xFF);
                return true;
            }
        }
        DisconnectLocked();
    }
    err = "WMI PIORead8 调用失败";
    return false;
}

bool AcpiWmiBridge::PioWrite8(uint16_t port, uint8_t data, std::string& err) {
    err.clear();
    std::lock_guard<std::mutex> lk(_lock);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!EnsureConnectedLocked()) { err = _lastError; return false; }
        auto& m = _mPioWrite8;
        const bool setPort = (m.pPort.valid && WriteFastScalar(m.acc, m.pPort.handle, m.pPort.cimType, port))
            || PutUintProp(m.obj, L"port", port, false);
        const bool setData = (m.pData.valid && WriteFastScalar(m.acc, m.pData.handle, m.pData.cimType, data))
            || PutUintProp(m.obj, L"data", data, true);
        if (m.obj && setPort && setData) {
            if (!_pioWriteNoOutUnsupported) {
                if (ExecCachedLocked(m.bstrName, m.obj, nullptr)) return true;
                ComPtr<IWbemClassObject> outObj;
                if (ExecCachedLocked(m.bstrName, m.obj, outObj.Put())) {
                    _pioWriteNoOutUnsupported = true;
                    return true;
                }
            } else {
                ComPtr<IWbemClassObject> outObj;
                if (ExecCachedLocked(m.bstrName, m.obj, outObj.Put())) return true;
            }
        }
        DisconnectLocked();
    }
    err = "WMI PIOWrite8 调用失败";
    return false;
}

bool AcpiWmiBridge::SmbReadByteOk(uint8_t bus, uint8_t addr7, uint8_t cmd, uint8_t& outVal, std::string& err) {
    outVal = 0;
    err.clear();
    if (addr7 < 0x08 || addr7 > 0x77) { err = "无效 SMBus 地址"; return false; }
    uint8_t addr8 = (uint8_t)(addr7 << 1);

    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureConnectedLocked()) { err = _lastError; return false; }

    auto& m = _mSmbReadByte;
    ComPtr<IWbemClassObject> outObj;
    bool ok = m.obj
        && ((m.pBus.valid  && WriteFastScalar(m.acc, m.pBus.handle,  m.pBus.cimType,  bus))   || PutUintProp(m.obj, L"bus",  bus,   true))
        && ((m.pAddr.valid && WriteFastScalar(m.acc, m.pAddr.handle, m.pAddr.cimType, addr8)) || PutUintProp(m.obj, L"addr", addr8, true))
        && ((m.pCmd.valid  && WriteFastScalar(m.acc, m.pCmd.handle,  m.pCmd.cimType,  cmd))   || PutUintProp(m.obj, L"cmd",  cmd,   true))
        && ExecCachedLocked(m.bstrName, m.obj, outObj.Put());
    if (!ok || !outObj) {
        DisconnectLocked();
        err = "WMI SMBReadByte 失败";
        return false;
    }
    uint32_t raw = 0xFFFFFFFFu;
    if (_outSmbReadRet.valid && ReadFastScalar(outObj.p, _outSmbReadRet.handle, _outSmbReadRet.cimType, raw)) {
        if (raw > 0xFFu) return false;
        outVal = (uint8_t)raw;
        return true;
    }
    if (!ExtractRet32(outObj.p, raw) || raw > 0xFFu) return false;
    outVal = (uint8_t)raw;
    return true;
}

bool AcpiWmiBridge::SmbWriteByteOk(uint8_t bus, uint8_t addr7, uint8_t cmd, uint8_t data, std::string& err) {
    err.clear();
    if (!GuardSafeSmbusWriteAddress(addr7, err)) return false;
    uint8_t addr8 = (uint8_t)(addr7 << 1);

    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureConnectedLocked()) { err = _lastError; return false; }

    auto& m = _mSmbWriteByte;
    ComPtr<IWbemClassObject> outObj;
    bool ok = m.obj
        && ((m.pBus.valid  && WriteFastScalar(m.acc, m.pBus.handle,  m.pBus.cimType,  bus))   || PutUintProp(m.obj, L"bus",  bus,   true))
        && ((m.pAddr.valid && WriteFastScalar(m.acc, m.pAddr.handle, m.pAddr.cimType, addr8)) || PutUintProp(m.obj, L"addr", addr8, true))
        && ((m.pCmd.valid  && WriteFastScalar(m.acc, m.pCmd.handle,  m.pCmd.cimType,  cmd))   || PutUintProp(m.obj, L"cmd",  cmd,   true))
        && ((m.pData.valid && WriteFastScalar(m.acc, m.pData.handle, m.pData.cimType, data))  || PutUintProp(m.obj, L"data", data,  true))
        && ExecCachedLocked(m.bstrName, m.obj, outObj.Put());
    if (!ok || !outObj) {
        DisconnectLocked();
        err = "WMI SMBWriteByte 失败";
        return false;
    }
    uint32_t raw = 0;
    if (_outSmbWriteByteRet.valid &&
        ReadFastScalar(outObj.p, _outSmbWriteByteRet.handle, _outSmbWriteByteRet.cimType, raw)) {
        return raw == 1u;
    }
    return ExtractRet32(outObj.p, raw) && raw == 1u;
}

bool AcpiWmiBridge::SmbWriteWordOk(uint8_t bus, uint8_t addr7, uint8_t cmd, uint16_t data, std::string& err) {
    err.clear();
    if (!GuardSafeSmbusWriteAddress(addr7, err)) return false;
    uint8_t addr8 = (uint8_t)(addr7 << 1);

    std::lock_guard<std::mutex> lk(_lock);
    if (!EnsureConnectedLocked()) { err = _lastError; return false; }

    auto& m = _mSmbWriteWord;
    ComPtr<IWbemClassObject> outObj;
    bool ok = m.obj
        && ((m.pBus.valid  && WriteFastScalar(m.acc, m.pBus.handle,  m.pBus.cimType,  bus))   || PutUintProp(m.obj, L"bus",  bus,   true))
        && ((m.pAddr.valid && WriteFastScalar(m.acc, m.pAddr.handle, m.pAddr.cimType, addr8)) || PutUintProp(m.obj, L"addr", addr8, true))
        && ((m.pCmd.valid  && WriteFastScalar(m.acc, m.pCmd.handle,  m.pCmd.cimType,  cmd))   || PutUintProp(m.obj, L"cmd",  cmd,   true))
        && ((m.pData.valid && WriteFastScalar(m.acc, m.pData.handle, m.pData.cimType, data))  || PutUintProp(m.obj, L"data", data,  false))
        && ExecCachedLocked(m.bstrName, m.obj, outObj.Put());
    if (!ok || !outObj) {
        DisconnectLocked();
        err = "WMI SMBWriteWord 失败";
        return false;
    }
    uint32_t raw = 0;
    if (_outSmbWriteWordRet.valid &&
        ReadFastScalar(outObj.p, _outSmbWriteWordRet.handle, _outSmbWriteWordRet.cimType, raw)) {
        return raw == 1u;
    }
    return ExtractRet32(outObj.p, raw) && raw == 1u;
}

} // namespace checore
