#pragma once

#include "core/types.hpp"
#include <windows.h>
#include <climits>
#include <cmath>
#include <string>
#include <vector>

namespace checore {

// RAII Win32 HANDLE wrapper
struct UniqueHandle {
    HANDLE h = nullptr;
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE handle) : h(handle) {}
    ~UniqueHandle() { Reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h(o.h) { o.h = nullptr; }
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) { Reset(); h = o.h; o.h = nullptr; }
        return *this;
    }
    void Reset(HANDLE nh = nullptr) {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = nh;
    }
    bool Valid() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
    HANDLE Get() const { return h; }
};

// Minimal zero-dependency JSON AST
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<JsonValue> arr;
    std::vector<std::pair<std::string, JsonValue>> obj;

    static JsonValue MakeNull() { return JsonValue{}; }
    static JsonValue MakeBool(bool v) { JsonValue j; j.type = Type::Bool; j.b = v; return j; }
    static JsonValue MakeInt(int64_t v) { JsonValue j; j.type = Type::Number; j.num = (double)v; return j; }
    static JsonValue MakeDouble(double v) { JsonValue j; j.type = Type::Number; j.num = v; return j; }
    static JsonValue MakeString(const std::string& v) { JsonValue j; j.type = Type::String; j.str = v; return j; }
    static JsonValue MakeArray() { JsonValue j; j.type = Type::Array; return j; }
    static JsonValue MakeObject() { JsonValue j; j.type = Type::Object; return j; }

    void Set(const std::string& k, JsonValue v) {
        if (type != Type::Object) type = Type::Object;
        for (auto& kv : obj) {
            if (kv.first == k) { kv.second = std::move(v); return; }
        }
        obj.emplace_back(k, std::move(v));
    }
    void Push(JsonValue v) {
        if (type != Type::Array) type = Type::Array;
        arr.push_back(std::move(v));
    }

    const JsonValue* Find(const std::string& k) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : obj) {
            if (kv.first == k) return &kv.second;
        }
        return nullptr;
    }
    std::string AsString(const std::string& def = "") const { return type == Type::String ? str : def; }
    int AsInt(int def = 0) const {
        if (type != Type::Number || !std::isfinite(num)) return def;
        if (num >= (double)INT_MAX) return INT_MAX;
        if (num <= (double)INT_MIN) return INT_MIN;
        return (int)num;
    }
    bool AsBool(bool def = false) const { return type == Type::Bool ? b : def; }
};

bool ParseJson(const std::string& input, JsonValue& out);
std::string DumpJson(const JsonValue& val, bool pretty = true);

// String & path helpers
std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& s);
std::string ToLowerAscii(const std::string& s);
std::string TrimAscii(const std::string& s);
const std::wstring& GetExePath();
const std::wstring& GetExeDir();
std::wstring GetConfigPath();
std::wstring GetBaselinePath();

// File I/O (atomic replace with mutex)
bool ReadFileUtf8(const std::wstring& path, std::string& out);
bool WriteFileAtomicUtf8(const std::wstring& path, const std::string& content, std::string& err);
bool FileExistsW(const std::wstring& path);
void LogCrash(const char* scope, const std::string& msg);

// System / Security / Theme / Memory
bool IsAdministrator();
bool IsWindowsLightTheme(const wchar_t* valueName);
void TrimProcessMemory();
std::wstring GetProtectedRuntimeExePath();
bool VerifyAdminOnlyWriteAcl(const std::wstring& exePath, std::string& reason);
bool IsAutoStartEnabled();
bool SetAutoStart(bool enable, std::string& err);

// Shared memory IPC helper
class SnapshotShmClient {
public:
    SnapshotShmClient() = default;
    ~SnapshotShmClient() { Close(); }
    bool OpenOrCreate(bool create, const wchar_t* name = kShmName);
    bool OpenReadOnly(const wchar_t* name = kShmName);
    void Close();
    bool IsOpen() const { return _view != nullptr; }
    void SetDaemon(HWND hwnd, bool admin);
    void SetPanel(HWND hwnd);
    void SetPanelClosedTick(ULONGLONG tick);
    void SetAutoStartState(bool enabled);
    bool ReadCopy(SharedSnapshotShm& out) const;
    void WriteMouse(const MouseSnapshot& m);
    void WriteMouseSetting(int dpi, int hz);
    void WriteKeyboard(const KeyboardSnapshot& kb);
    void WriteMotherboard(const SystemSnapshot& s, bool fanManualOverride);
    bool ReadIntoSnapshot(SystemSnapshot& s) const;
    static void DecodeMouse(const SharedSnapshotShm& src, MouseSnapshot& mouse);
    static void DecodeKeyboard(const SharedSnapshotShm& src, KeyboardSnapshot& kb);

private:
    UniqueHandle _mapping;
    UniqueHandle _writer;
    SharedSnapshotShm* _view = nullptr;
};

} // namespace checore
