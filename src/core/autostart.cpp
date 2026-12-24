#include "core/util.hpp"
#include <aclapi.h>
#include <sddl.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace checore {

// ---- Hardened Task Scheduler Auto-Start (H7 & M11) ----

std::wstring GetProtectedRuntimeExePath() {
    std::wstring curExe = GetExePath();
    std::wstring curDir = GetExeDir();
    size_t slash = curDir.find_last_of(L"\\/");
    std::wstring dirName = (slash == std::wstring::npos) ? curDir : curDir.substr(slash + 1);
    if (_wcsicmp(dirName.c_str(), L"runtime") == 0) return curExe;
    std::wstring baseRoot = (slash == std::wstring::npos) ? curDir : curDir.substr(0, slash);
    return baseRoot + L"\\runtime\\CheCore.exe";
}

static bool RunSchtasks(const std::wstring& args, DWORD timeoutMs, DWORD& exitCode, std::string& stdoutText, std::string& stderrText) {
    exitCode = (DWORD)-1;
    stdoutText.clear();
    stderrText.clear();

    wchar_t sysDir[MAX_PATH] = {};
    UINT sysLen = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (sysLen == 0 || sysLen >= MAX_PATH) return false;
    std::wstring exe = std::wstring(sysDir, sysLen) + L"\\schtasks.exe";
    std::wstring cmdLine = L"\"" + exe + L"\" " + args;

    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE outRd = nullptr, outWr = nullptr, errRd = nullptr, errWr = nullptr;
    if (!CreatePipe(&outRd, &outWr, &sa, 0)) return false;
    if (!CreatePipe(&errRd, &errWr, &sa, 0)) { CloseHandle(outRd); CloseHandle(outWr); return false; }
    SetHandleInformation(outRd, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errRd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = outWr;
    si.hStdError = errWr;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    BOOL ok = CreateProcessW(exe.c_str(), mutableCmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(outWr);
    CloseHandle(errWr);
    if (!ok) {
        CloseHandle(outRd);
        CloseHandle(errRd);
        stderrText = "无法启动 schtasks.exe";
        return false;
    }

    // Drain pipes concurrently with timeout
    auto drainPipe = [](HANDLE pipe, std::string& dst) {
        char buf[1024];
        DWORD avail = 0;
        while (PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD rd = 0;
            if (!ReadFile(pipe, buf, std::min<DWORD>(avail, sizeof(buf)), &rd, nullptr) || rd == 0) break;
            dst.append(buf, rd);
        }
    };

    ULONGLONG deadline = GetTickCount64() + timeoutMs;
    bool finished = false;
    while (GetTickCount64() < deadline) {
        drainPipe(outRd, stdoutText);
        drainPipe(errRd, stderrText);
        if (WaitForSingleObject(pi.hProcess, 25) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
    }
    drainPipe(outRd, stdoutText);
    drainPipe(errRd, stderrText);

    if (!finished) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 200);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(outRd);
        CloseHandle(errRd);
        stderrText = "schtasks 执行超时";
        return false;
    }

    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(outRd);
    CloseHandle(errRd);
    return true;
}

static bool CheckDaclAdminOnly(const std::wstring& path, const char* label, std::string& reason) {
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        reason = std::string(label) + " 不存在";
        return false;
    }
    if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        reason = std::string(label) + " 不允许为符号链接或挂载点";
        return false;
    }

    PSID ownerSid = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    DWORD rc = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
                                     OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                                     &ownerSid, nullptr, &dacl, nullptr, &sd);
    if (rc != ERROR_SUCCESS || !dacl || !ownerSid) {
        if (sd) LocalFree(sd);
        reason = std::string(label) + " 无法读取安全描述符";
        return false;
    }

    PSID adminSid = nullptr, systemSid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-5-32-544", &adminSid) ||
        !ConvertStringSidToSidW(L"S-1-5-18", &systemSid)) {
        if (adminSid) LocalFree(adminSid);
        if (systemSid) LocalFree(systemSid);
        LocalFree(sd);
        reason = "无法初始化安全标识符";
        return false;
    }

    if (!EqualSid(ownerSid, adminSid) && !EqualSid(ownerSid, systemSid)) {
        LPWSTR sidStr = nullptr;
        ConvertSidToStringSidW(ownerSid, &sidStr);
        reason = std::string(label) + " 所有者非管理员或 SYSTEM (" + (sidStr ? WideToUtf8(sidStr) : "?") + ")";
        if (sidStr) LocalFree(sidStr);
        LocalFree(adminSid);
        LocalFree(systemSid);
        LocalFree(sd);
        return false;
    }

    const DWORD dangerous = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES
                          | DELETE | FILE_DELETE_CHILD | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;

    ACL_SIZE_INFORMATION info = {};
    bool ok = true;
    if (GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation)) {
        for (DWORD i = 0; i < info.AceCount; i++) {
            LPVOID acePtr = nullptr;
            if (!GetAce(dacl, i, &acePtr)) continue;
            auto* hdr = (ACE_HEADER*)acePtr;
            if (hdr->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
            auto* allow = (ACCESS_ALLOWED_ACE*)acePtr;
            PSID sid = (PSID)&allow->SidStart;
            if ((adminSid && EqualSid(sid, adminSid)) || (systemSid && EqualSid(sid, systemSid))) continue;
            if ((allow->Mask & dangerous) != 0) {
                LPWSTR sidStr = nullptr;
                ConvertSidToStringSidW(sid, &sidStr);
                reason = std::string(label) + " 存在非管理员写入权限 (" + (sidStr ? WideToUtf8(sidStr) : "?") + ")";
                if (sidStr) LocalFree(sidStr);
                ok = false;
                break;
            }
        }
    }

    if (adminSid) LocalFree(adminSid);
    if (systemSid) LocalFree(systemSid);
    LocalFree(sd);
    return ok;
}

bool VerifyAdminOnlyWriteAcl(const std::wstring& exePath, std::string& reason) {
    if (!FileExistsW(exePath)) { reason = "目标程序文件不存在"; return false; }
    size_t slash = exePath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) { reason = "目标目录无效"; return false; }
    std::wstring dir = exePath.substr(0, slash);
    if (!CheckDaclAdminOnly(dir, "目录", reason)) return false;
    if (!CheckDaclAdminOnly(exePath, "程序文件", reason)) return false;
    return true;
}

static void EnableOwnershipPrivilegesBestEffort() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return;
    for (const wchar_t* name : { SE_TAKE_OWNERSHIP_NAME, SE_RESTORE_NAME }) {
        TOKEN_PRIVILEGES tp = {};
        if (LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid)) {
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            AdjustTokenPrivileges(tok, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        }
    }
    CloseHandle(tok);
}

static bool ApplyDirAdminOnlyAcl(const std::wstring& dirPath) {
    DWORD attr = GetFileAttributesW(dirPath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
    EnableOwnershipPrivilegesBestEffort();
    PSID adminSid = nullptr, systemSid = nullptr, usersSid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-5-32-544", &adminSid) ||
        !ConvertStringSidToSidW(L"S-1-5-18", &systemSid) ||
        !ConvertStringSidToSidW(L"S-1-5-32-545", &usersSid)) {
        if (adminSid) LocalFree(adminSid);
        if (systemSid) LocalFree(systemSid);
        if (usersSid) LocalFree(usersSid);
        return false;
    }

    EXPLICIT_ACCESSW ea[3] = {};
    auto initEa = [](EXPLICIT_ACCESSW& e, PSID sid, DWORD perms, DWORD inherit) {
        e.grfAccessPermissions = perms;
        e.grfAccessMode = SET_ACCESS;
        e.grfInheritance = inherit;
        e.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        e.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        e.Trustee.ptstrName = (LPWSTR)sid;
    };

    PACL dirAcl = nullptr;
    initEa(ea[0], systemSid, FILE_ALL_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT);
    initEa(ea[1], adminSid, FILE_ALL_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT);
    initEa(ea[2], usersSid, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE, SUB_CONTAINERS_AND_OBJECTS_INHERIT);
    bool ok = (SetEntriesInAclW(3, ea, nullptr, &dirAcl) == ERROR_SUCCESS) &&
              (SetNamedSecurityInfoW((LPWSTR)dirPath.c_str(), SE_FILE_OBJECT,
                                     OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
                                         PROTECTED_DACL_SECURITY_INFORMATION,
                                     adminSid, nullptr, dirAcl, nullptr) == ERROR_SUCCESS);
    if (dirAcl) LocalFree(dirAcl);
    LocalFree(adminSid);
    LocalFree(systemSid);
    LocalFree(usersSid);
    return ok;
}

static bool ApplyFileAdminOnlyAcl(const std::wstring& exePath) {
    DWORD attr = GetFileAttributesW(exePath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
    EnableOwnershipPrivilegesBestEffort();
    PSID adminSid = nullptr, systemSid = nullptr, usersSid = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-5-32-544", &adminSid) ||
        !ConvertStringSidToSidW(L"S-1-5-18", &systemSid) ||
        !ConvertStringSidToSidW(L"S-1-5-32-545", &usersSid)) {
        if (adminSid) LocalFree(adminSid);
        if (systemSid) LocalFree(systemSid);
        if (usersSid) LocalFree(usersSid);
        return false;
    }

    EXPLICIT_ACCESSW ea[3] = {};
    auto initEa = [](EXPLICIT_ACCESSW& e, PSID sid, DWORD perms) {
        e.grfAccessPermissions = perms;
        e.grfAccessMode = SET_ACCESS;
        e.grfInheritance = NO_INHERITANCE;
        e.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        e.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        e.Trustee.ptstrName = (LPWSTR)sid;
    };

    PACL fileAcl = nullptr;
    initEa(ea[0], systemSid, FILE_ALL_ACCESS);
    initEa(ea[1], adminSid, FILE_ALL_ACCESS);
    initEa(ea[2], usersSid, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE);
    bool ok = (SetEntriesInAclW(3, ea, nullptr, &fileAcl) == ERROR_SUCCESS) &&
              (SetNamedSecurityInfoW((LPWSTR)exePath.c_str(), SE_FILE_OBJECT,
                                     OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
                                         PROTECTED_DACL_SECURITY_INFORMATION,
                                     adminSid, nullptr, fileAcl, nullptr) == ERROR_SUCCESS);
    if (fileAcl) LocalFree(fileAcl);
    LocalFree(adminSid);
    LocalFree(systemSid);
    LocalFree(usersSid);
    return ok;
}

static std::string ExtractXmlTag(const std::string& xml, const char* tag) {
    std::string open = std::string("<") + tag + ">";
    std::string close = std::string("</") + tag + ">";
    size_t a = xml.find(open);
    if (a == std::string::npos) return "";
    a += open.size();
    size_t b = xml.find(close, a);
    if (b == std::string::npos) return "";
    return TrimAscii(xml.substr(a, b - a));
}

bool IsAutoStartEnabled() {
    DWORD code = 0;
    std::string xml, errOut;
    if (!RunSchtasks(L"/Query /TN \"CheCore_AutoStart\" /XML", 4000, code, xml, errOut) || code != 0)
        return false;
    // schtasks /XML outputs UTF-16LE (with or without FF FE BOM) on some locales
    const bool hasUtf16Bom = xml.size() >= 2 && (uint8_t)xml[0] == 0xFF && (uint8_t)xml[1] == 0xFE;
    if (hasUtf16Bom || (xml.size() >= 4 && xml[1] == '\0')) {
        size_t wlen = xml.size() / 2;
        std::wstring ws((const wchar_t*)xml.data(), wlen);
        if (!ws.empty() && ws[0] == 0xFEFF) ws.erase(0, 1);
        xml = WideToUtf8(ws);
    }
    std::string enabled = ToLowerAscii(ExtractXmlTag(xml, "Enabled"));
    if (enabled == "false") return false;
    std::string rl = ToLowerAscii(ExtractXmlTag(xml, "RunLevel"));
    if (rl != "highestavailable") return false;
    size_t firstExec = xml.find("<Exec");
    if (firstExec == std::string::npos || xml.find("<Exec", firstExec + 5) != std::string::npos)
        return false;
    std::string argsTag = ExtractXmlTag(xml, "Arguments");
    if (argsTag != "--startup") return false;
    std::string cmd = ExtractXmlTag(xml, "Command");
    if (cmd.size() >= 2 && cmd.front() == '"' && cmd.back() == '"') cmd = cmd.substr(1, cmd.size() - 2);
    if (cmd.empty()) return false;

    wchar_t fullCmd[MAX_PATH * 2] = {}, fullExp[MAX_PATH * 2] = {};
    DWORD nCmd = GetFullPathNameW(Utf8ToWide(cmd).c_str(), MAX_PATH * 2, fullCmd, nullptr);
    DWORD nExp = GetFullPathNameW(GetProtectedRuntimeExePath().c_str(), MAX_PATH * 2, fullExp, nullptr);
    if (nCmd == 0 || nCmd >= MAX_PATH * 2 || nExp == 0 || nExp >= MAX_PATH * 2) return false;
    if (_wcsicmp(fullCmd, fullExp) != 0) return false;

    std::string reason;
    return VerifyAdminOnlyWriteAcl(fullCmd, reason);
}

bool SetAutoStart(bool enable, std::string& err) {
    err.clear();
    if (!IsAdministrator()) {
        err = "配置开机自启需要管理员权限";
        return false;
    }
    DWORD code = 0;
    std::string out, errOut;
    if (!enable) {
        if (!RunSchtasks(L"/Delete /F /TN \"CheCore_AutoStart\"", 5000, code, out, errOut)) {
            err = errOut;
            return false;
        }
        if (code == 0) return true;
        DWORD qCode = 0;
        std::string qOut, qErr;
        if (RunSchtasks(L"/Query /TN \"CheCore_AutoStart\"", 3000, qCode, qOut, qErr) && qCode != 0)
            return true;
        err = "删除开机计划任务失败";
        return false;
    }

    std::wstring curExe = GetExePath();
    std::wstring targetExe = GetProtectedRuntimeExePath();
    size_t slash = targetExe.find_last_of(L"\\/");
    std::wstring targetDir = targetExe.substr(0, slash);
    CreateDirectoryW(targetDir.c_str(), nullptr);
    if (!ApplyDirAdminOnlyAcl(targetDir)) {
        err = "设置 runtime 目录管理员 ACL 失败";
        return false;
    }

    wchar_t fCur[MAX_PATH * 2] = {}, fTgt[MAX_PATH * 2] = {};
    DWORD nCur = GetFullPathNameW(curExe.c_str(), MAX_PATH * 2, fCur, nullptr);
    DWORD nTgt = GetFullPathNameW(targetExe.c_str(), MAX_PATH * 2, fTgt, nullptr);
    if (nCur == 0 || nCur >= MAX_PATH * 2 || nTgt == 0 || nTgt >= MAX_PATH * 2) {
        err = "解析程序路径失败";
        return false;
    }
    if (_wcsicmp(fCur, fTgt) != 0) {
        DWORD tgtAttr = GetFileAttributesW(targetExe.c_str());
        if (tgtAttr != INVALID_FILE_ATTRIBUTES && (tgtAttr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            err = "目标 runtime 程序存在异常链接";
            return false;
        }
        std::wstring staged = targetExe + L".tmp." + std::to_wstring(GetCurrentProcessId());
        DWORD stagedAttr = GetFileAttributesW(staged.c_str());
        if (stagedAttr != INVALID_FILE_ATTRIBUTES) {
            if ((stagedAttr & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                err = "临时部署路径存在异常链接";
                return false;
            }
            DeleteFileW(staged.c_str());
        }
        if (!CopyFileW(curExe.c_str(), staged.c_str(), TRUE)) {
            err = "部署受保护程序副本失败";
            return false;
        }
        if (!MoveFileExW(staged.c_str(), targetExe.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(staged.c_str());
            err = "替换受保护程序副本失败";
            return false;
        }
        std::wstring cfgSrc = GetConfigPath();
        std::wstring cfgDst = targetDir + L"\\config.json";
        if (FileExistsW(cfgSrc) && !FileExistsW(cfgDst)) CopyFileW(cfgSrc.c_str(), cfgDst.c_str(), TRUE);
    }

    if (!ApplyFileAdminOnlyAcl(targetExe)) {
        err = "设置 runtime 程序文件管理员 ACL 失败";
        return false;
    }

    std::string aclReason;
    if (!VerifyAdminOnlyWriteAcl(targetExe, aclReason)) {
        err = "安全校验未通过: " + aclReason;
        return false;
    }

    std::wstring tr = L"\\\"" + targetExe + L"\\\" --startup";
    std::wstring createArgs = L"/Create /F /TN \"CheCore_AutoStart\" /SC ONLOGON /RL HIGHEST /TR \"" + tr + L"\"";
    if (!RunSchtasks(createArgs, 5000, code, out, errOut) || code != 0) {
        err = "创建开机计划任务失败";
        return false;
    }
    if (!IsAutoStartEnabled()) {
        err = "计划任务创建后校验失败";
        return false;
    }
    return true;
}

} // namespace checore
