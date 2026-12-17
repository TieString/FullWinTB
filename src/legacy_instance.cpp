#include "legacy_instance.h"

#include <windows.h>
#include <tlhelp32.h>
#include <array>
#include <cstddef>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace fullwintb {
namespace {

using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr DWORD exitTimeout = 2500;
constexpr wchar_t legacyHost[] = L"AuraBarHost";
constexpr wchar_t laterHost[] = L"AuraBar.Window";

bool OwnedByCurrentUser(HANDLE process) {
    HANDLE local = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &local)) return false;
    const Handle localToken(local, CloseHandle);
    HANDLE remote = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &remote)) return false;
    const Handle remoteToken(remote, CloseHandle);
    constexpr DWORD capacity = sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE;
    alignas(TOKEN_USER) std::array<std::byte, capacity> localInfo{}, remoteInfo{};
    DWORD size = 0;
    return GetTokenInformation(localToken.get(), TokenUser, localInfo.data(), capacity, &size) &&
           GetTokenInformation(remoteToken.get(), TokenUser, remoteInfo.data(), capacity, &size) &&
           EqualSid(reinterpret_cast<const TOKEN_USER*>(localInfo.data())->User.Sid,
                    reinterpret_cast<const TOKEN_USER*>(remoteInfo.data())->User.Sid);
}

bool IsLegacyAuraBar(HANDLE process, const wchar_t* instanceName) {
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) return false;
    path.resize(length);
    // Older AuraBar builds have no VERSIONINFO. Check their compiled identifiers.
    std::ifstream file(std::filesystem::path(path), std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0 || size > 8 * 1024 * 1024) return false;
    std::string bytes(static_cast<std::size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return false;
    const auto contains = [&bytes](const wchar_t* id) {
        return bytes.find(std::string_view(reinterpret_cast<const char*>(id),
                                          (std::wcslen(id) + 1) * sizeof(wchar_t))) != std::string::npos;
    };
    return contains(instanceName) && (contains(legacyHost) || contains(laterHost)) &&
           contains(L"Software\\AuraBar");
}

struct LegacyWindows {
    DWORD process;
    HWND host = nullptr;
    bool any = false;
};

BOOL CALLBACK CollectLegacyWindows(HWND window, LPARAM data) {
    auto& windows = *reinterpret_cast<LegacyWindows*>(data);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner != windows.process) return TRUE;
    windows.any = true;
    wchar_t name[32]{};
    GetClassNameW(window, name, ARRAYSIZE(name));
    if (std::wcscmp(name, legacyHost) == 0 || std::wcscmp(name, laterHost) == 0)
        windows.host = window;
    return TRUE;
}

bool IsStale(HANDLE process) {
    FILETIME created{}, exited{}, kernel{}, user{}, now{};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return false;
    GetSystemTimeAsFileTime(&now);
    const ULARGE_INTEGER start{created.dwLowDateTime, created.dwHighDateTime};
    const ULARGE_INTEGER current{now.dwLowDateTime, now.dwHighDateTime};
    return current.QuadPart >= start.QuadPart + 5ULL * 10'000'000;
}

} // namespace

bool CloseLegacyAuraBar(const wchar_t* instanceName) {
    DWORD localSession = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &localSession)) return false;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    const Handle entries(snapshot, CloseHandle);

    DWORD legacyPid = 0;
    Handle legacy(nullptr, CloseHandle);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(entries.get(), &entry); more; more = Process32NextW(entries.get(), &entry)) {
        if (_wcsicmp(entry.szExeFile, L"AuraBar.exe") != 0) continue;
        DWORD session = 0;
        if (!ProcessIdToSessionId(entry.th32ProcessID, &session) || session != localSession) continue;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID),
                       CloseHandle);
        if (!process || !OwnedByCurrentUser(process.get()) || !IsLegacyAuraBar(process.get(), instanceName)) continue;
        if (legacy) return false;
        legacyPid = entry.th32ProcessID;
        legacy = std::move(process);
    }
    if (!legacy) return false;

    LegacyWindows windows{legacyPid};
    if (!EnumWindows(CollectLegacyWindows, reinterpret_cast<LPARAM>(&windows))) return false;
    if (windows.host) {
        DWORD owner = 0;
        GetWindowThreadProcessId(windows.host, &owner);
        if (owner != legacyPid || !PostMessageW(windows.host, WM_CLOSE, 0, 0)) return false;
    } else {
        const HWND bar = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (windows.any || !IsStale(legacy.get()) || !bar || GetPropW(bar, L"AuraBar.LayerAttached")) return false;
        const Handle stop(OpenProcess(PROCESS_TERMINATE, FALSE, legacyPid), CloseHandle);
        // The original process handle stays open until the handoff finishes.
        if (!stop || WaitForSingleObject(legacy.get(), 0) != WAIT_TIMEOUT ||
            !TerminateProcess(stop.get(), 0)) return false;
    }
    return WaitForSingleObject(legacy.get(), exitTimeout) == WAIT_OBJECT_0;
}

} // namespace fullwintb
