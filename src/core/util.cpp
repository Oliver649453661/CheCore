#include "core/util.hpp"
#include <malloc.h>
#include <algorithm>
#include <atomic>
#include <cstdio>

namespace checore {

// ---- String conversions ----

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(const std::string& s) {
    std::string r = s;
    for (char& c : r) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return r;
}

std::string TrimAscii(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (unsigned char)s[a] <= ' ') a++;
    size_t b = s.size();
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    return s.substr(a, b - a);
}

const std::wstring& GetExePath() {
    static const std::wstring cached = []() {
        std::vector<wchar_t> buf(MAX_PATH * 2, L'\0');
        while (buf.size() <= 32768) {
            DWORD n = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
            if (n == 0) return std::wstring{};
            if (n < buf.size()) return std::wstring(buf.data(), n);
            buf.resize(buf.size() * 2, L'\0');
        }
        return std::wstring{};
    }();
    return cached;
}

const std::wstring& GetExeDir() {
    static const std::wstring cached = []() {
        std::wstring p = GetExePath();
        size_t pos = p.find_last_of(L"\\/");
        return pos == std::wstring::npos ? std::wstring(L".") : p.substr(0, pos);
    }();
    return cached;
}

std::wstring GetConfigPath() { return GetExeDir() + L"\\config.json"; }
std::wstring GetBaselinePath() { return GetExeDir() + L"\\bios_baseline.json"; }

bool FileExistsW(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool ReadFileUtf8(const std::wstring& path, std::string& out) {
    out.clear();
    UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.Valid()) return false;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(h.Get(), &sz) || sz.QuadPart < 0 || sz.QuadPart > 8 * 1024 * 1024) return false;
    out.resize((size_t)sz.QuadPart);
    DWORD total = 0;
    while (total < (DWORD)sz.QuadPart) {
        DWORD rd = 0;
        if (!ReadFile(h.Get(), &out[total], (DWORD)sz.QuadPart - total, &rd, nullptr) || rd == 0) break;
        total += rd;
    }
    if (total != sz.QuadPart) {
        out.clear();
        return false;
    }
    // Strip UTF-8 BOM if present
    if (out.size() >= 3 && (uint8_t)out[0] == 0xEF && (uint8_t)out[1] == 0xBB && (uint8_t)out[2] == 0xBF)
        out.erase(0, 3);
    return true;
}

bool WriteFileAtomicUtf8(const std::wstring& path, const std::string& content, std::string& err) {
    err.clear();
    static std::atomic<uint32_t> sTmpSeq{0};
    const uint32_t seq = sTmpSeq.fetch_add(1, std::memory_order_relaxed) + 1u;
    std::wstring tmp = path + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(seq);
    {
        UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!h.Valid()) {
            err = "无法创建临时文件";
            return false;
        }
        DWORD written = 0;
        if ((!content.empty() && (!WriteFile(h.Get(), content.data(), (DWORD)content.size(), &written, nullptr) ||
                                  written != content.size())) ||
            !FlushFileBuffers(h.Get())) {
            h.Reset();
            DeleteFileW(tmp.c_str());
            err = "写入临时文件失败";
            return false;
        }
    }
    if (FileExistsW(path)) {
        if (!ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr)) {
            if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                DeleteFileW(tmp.c_str());
                err = "原子替换文件失败";
                return false;
            }
        }
    } else {
        if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmp.c_str());
            err = "移动文件失败";
            return false;
        }
    }
    return true;
}

void LogCrash(const char* scope, const std::string& msg) {
    std::wstring path = GetExeDir() + L"\\CheCore.err.log";
    UniqueHandle h(CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.Valid()) return;
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    char hdr[96];
    std::snprintf(hdr, sizeof(hdr), "[%04d-%02d-%02d %02d:%02d:%02d] [%s] ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, scope ? scope : "ERR");
    std::string line = std::string(hdr) + msg + "\r\n";
    DWORD w = 0;
    WriteFile(h.Get(), line.data(), (DWORD)line.size(), &w, nullptr);
}

// ---- System / Security / Theme / Memory ----

bool IsAdministrator() {
    static const bool cached = []() {
        SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
        PSID adminGroup = nullptr;
        if (!AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                                      0, 0, 0, 0, 0, 0, &adminGroup))
            return false;
        BOOL isMember = FALSE;
        CheckTokenMembership(nullptr, adminGroup, &isMember);
        FreeSid(adminGroup);
        return isMember != FALSE;
    }();
    return cached;
}

bool IsWindowsLightTheme(const wchar_t* valueName) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &key) != ERROR_SUCCESS)
        return true;
    DWORD val = 1, sz = sizeof(val), type = 0;
    LONG rc = RegQueryValueExW(key, valueName, nullptr, &type, (LPBYTE)&val, &sz);
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS && type == REG_DWORD) ? (val != 0) : true;
}

void TrimProcessMemory() {
    _heapmin();
    HeapCompact(GetProcessHeap(), 0);
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

} // namespace checore
