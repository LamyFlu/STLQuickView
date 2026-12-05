#include <windows.h>
#include <msi.h>
#include <msiquery.h>
#include <restartmanager.h>
#include <shellapi.h>
#include <shlobj.h>
#include <string>
#include <vector>

namespace {
std::wstring Property(MSIHANDLE install, const wchar_t* name) {
    DWORD size = 0;
    wchar_t empty[1]{};
    if (MsiGetPropertyW(install, name, empty, &size) != ERROR_MORE_DATA) return {};
    std::wstring value(size + 1, L'\0');
    size = DWORD(value.size());
    if (MsiGetPropertyW(install, name, value.data(), &size) != ERROR_SUCCESS) return {};
    value.resize(size);
    return value;
}

// ---- Programs holding the installed files -----------------------------------------------------

// Terminates the processes that have the viewer or the shell DLL in `folder` open: the viewer
// itself, the preview host (prevhost.exe) and the thumbnail surrogate (dllhost.exe). Explorer
// and critical processes are never closed. Returns the processes that need more rights.
std::vector<DWORD> CloseLockers(std::wstring folder) {
    std::vector<DWORD> denied;
    if (folder.empty()) return denied;
    if (folder.back() != L'\\') folder += L'\\';
    const std::wstring files[] = {folder + L"StlQuickView.exe", folder + L"StlQuickViewShell.dll"};
    LPCWSTR names[] = {files[0].c_str(), files[1].c_str()};
    DWORD session{};
    wchar_t key[CCH_RM_SESSION_KEY + 1]{};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return denied;
    if (RmRegisterResources(session, ARRAYSIZE(names), names, 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
        std::vector<RM_PROCESS_INFO> info;
        UINT needed = 0, count = 0;
        DWORD reasons = 0, result;
        do {
            info.resize(needed);
            count = needed;
            result = RmGetList(session, &needed, &count, info.data(), &reasons);
        } while (result == ERROR_MORE_DATA);
        for (UINT i = 0; result == ERROR_SUCCESS && i < count; ++i) {
            const auto& process = info[i];
            const DWORD pid = process.Process.dwProcessId;
            if (process.ApplicationType == RmExplorer || process.ApplicationType == RmCritical ||
                pid == GetCurrentProcessId())
                continue;
            const HANDLE handle = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                              FALSE, pid);
            if (!handle) {
                if (GetLastError() == ERROR_ACCESS_DENIED) denied.push_back(pid);
                continue;
            }
            // Skip a process that exited and whose ID was reused meanwhile.
            FILETIME created{}, exited{}, kernel{}, user{};
            const bool same = GetProcessTimes(handle, &created, &exited, &kernel, &user) &&
                              CompareFileTime(&created, &process.Process.ProcessStartTime) == 0;
            if (same) {
                if (TerminateProcess(handle, 1)) WaitForSingleObject(handle, 5000);
                else if (GetLastError() == ERROR_ACCESS_DENIED) denied.push_back(pid);
            }
            CloseHandle(handle);
        }
    }
    RmEndSession(session);
    return denied;
}

// Closes the remaining processes with administrator rights (one UAC prompt).
void CloseElevated(const std::vector<DWORD>& pids) {
    if (pids.empty()) return;
    std::wstring arguments = L"/F";
    for (const DWORD pid : pids) arguments += L" /PID " + std::to_wstring(pid);
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring taskkill = std::wstring(system) + L"\\taskkill.exe";
    SHELLEXECUTEINFOW run{sizeof(run)};
    run.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    run.hwnd = GetForegroundWindow();
    run.lpVerb = L"runas";
    run.lpFile = taskkill.c_str();
    run.lpParameters = arguments.c_str();
    run.nShow = SW_HIDE;
    if (ShellExecuteExW(&run) && run.hProcess) {
        WaitForSingleObject(run.hProcess, 15000);
        CloseHandle(run.hProcess);
    }
}

// ---- Machine-wide Explorer bindings ---------------------------------------------------------

// Windows registers its own 3MF preview and thumbnail under HKLM. An all-users install takes
// those bindings over (like the per-user install does through HKCU), remembers what was there
// and puts it back on uninstall. Bindings owned by other apps are left alone.
constexpr wchar_t SavedKey[] = L"Software\\StlQuickView\\Installer\\ReplacedBindings";
constexpr wchar_t WindowsModel3d[] = L"{E64164EB-1AE0-4C50-BAEF-A413C2B3A4BC}";
constexpr wchar_t Preview[] = L"{8FA42D75-2473-4D80-93BA-D73BE4A577C2}";
constexpr wchar_t PlateThumbnail[] = L"{C3930DB2-AD88-4E7F-920B-47544E805C39}";
struct Binding { const wchar_t* key; const wchar_t* ours; const wchar_t* saved; };
constexpr Binding Bindings[] = {
    {L"Software\\Classes\\.3mf\\ShellEx\\{8895B1C6-B41F-4C1C-A562-0D564250836F}", Preview, L"Preview3mf"},
    {L"Software\\Classes\\.3mf\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}", PlateThumbnail, L"Thumbnail3mf"},
    {L"Software\\Classes\\.obj\\ShellEx\\{8895B1C6-B41F-4C1C-A562-0D564250836F}", Preview, L"PreviewObj"},
    {L"Software\\Classes\\.ply\\ShellEx\\{8895B1C6-B41F-4C1C-A562-0D564250836F}", Preview, L"PreviewPly"},
};

bool ReadString(const wchar_t* key, const wchar_t* name, std::wstring& value) {
    wchar_t buffer[256]{};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, buffer, &size) !=
        ERROR_SUCCESS)
        return false;
    value = buffer;
    return true;
}

bool WriteString(const wchar_t* key, const wchar_t* name, const std::wstring& value) {
    HKEY handle{};
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, key, 0, nullptr, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &handle,
                        nullptr) != ERROR_SUCCESS)
        return false;
    const auto result = RegSetValueExW(handle, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                       DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(handle);
    return result == ERROR_SUCCESS;
}

void DeleteValue(const wchar_t* key, const wchar_t* name) {
    HKEY handle{};
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &handle) != ERROR_SUCCESS) return;
    RegDeleteValueW(handle, name);
    RegCloseKey(handle);
}

bool ForAllUsers(MSIHANDLE install) { return Property(install, L"CustomActionData") == L"1"; }
}

// The new setup is started from the custom-action process, which Windows does not let put a window
// in front, and this setup closes right after: the Chinese window would open behind other windows.
// Wait for it (while this setup's window still has the foreground) and hand the foreground over,
// by joining the input of the window in front for the moment of the switch.
void BringToFront(DWORD processId) {
    struct Search { DWORD process; HWND found; };
    for (int attempt = 0; attempt < 100; ++attempt) {   // up to about 10 seconds
        Search search{processId, nullptr};
        EnumWindows([](HWND window, LPARAM data) -> BOOL {
            auto& s = *reinterpret_cast<Search*>(data);
            DWORD owner = 0;
            GetWindowThreadProcessId(window, &owner);
            if (owner != s.process || !IsWindowVisible(window) || GetWindow(window, GW_OWNER)) return TRUE;
            s.found = window;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&search));
        if (search.found) {
            const HWND front = GetForegroundWindow();
            const DWORD frontThread = front ? GetWindowThreadProcessId(front, nullptr) : 0;
            const DWORD self = GetCurrentThreadId();
            const bool joined = frontThread && frontThread != self && AttachThreadInput(self, frontThread, TRUE);
            SetForegroundWindow(search.found);
            BringWindowToTop(search.found);
            if (joined) AttachThreadInput(self, frontThread, FALSE);
            return;
        }
        Sleep(100);
    }
}

// Language page, Traditional Chinese chosen: starts the installer again with the embedded
// Chinese transform (build-msi.ps1 stores it as "zhTW") and marks this one to close quietly.
extern "C" __declspec(dllexport) UINT WINAPI RelaunchInChinese(MSIHANDLE install) {
    const auto package = Property(install, L"OriginalDatabase");
    wchar_t system[MAX_PATH]{};
    if (package.empty() || !GetSystemDirectoryW(system, MAX_PATH)) return ERROR_SUCCESS;
    const std::wstring msiexec = std::wstring(system) + L"\\msiexec.exe";
    std::wstring command = L"\"" + msiexec + L"\" /i \"" + package + L"\" TRANSFORMS=\":zhTW\" QV_LANG_DONE=1";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(msiexec.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
        return ERROR_SUCCESS;   // stays in English
    AllowSetForegroundWindow(process.dwProcessId);
    BringToFront(process.dwProcessId);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    MsiSetPropertyW(install, L"QV_RELAUNCHED", L"1");
    return ERROR_SUCCESS;
}

extern "C" __declspec(dllexport) UINT WINAPI NotifyExplorer(MSIHANDLE) {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSHNOWAIT, nullptr, nullptr);
    return ERROR_SUCCESS;
}

// Opens STL Quick View's page in Settings > Default apps. The page has to be addressed by where
// the app is registered: HKLM for an all-users install, HKCU for a per-user one. The wrong one
// opens a page built from stale or missing data (for example without .3mf).
extern "C" __declspec(dllexport) UINT WINAPI OpenDefaultApps(MSIHANDLE install) {
    const bool allUsers = Property(install, L"ALLUSERS") == L"1";
    const auto opened = ShellExecuteW(nullptr, L"open",
        allUsers ? L"ms-settings:defaultapps?registeredAppMachine=STL%20Quick%20View"
                 : L"ms-settings:defaultapps?registeredAppUser=STL%20Quick%20View",
        nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(opened) <= 32)
        ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
    return ERROR_SUCCESS;
}

// UI sequence, after the user confirmed: closes the programs using the installed files. For a
// per-user install, programs it may not close (another user's, or elevated ones) are closed with
// administrator rights after a UAC prompt. An all-users install already runs elevated and
// closes them in CloseRunningAppsElevated, so it does not prompt twice.
extern "C" __declspec(dllexport) UINT WINAPI CloseRunningAppsUi(MSIHANDLE install) {
    const auto denied = CloseLockers(Property(install, L"INSTALLFOLDER"));
    if (Property(install, L"ALLUSERS") != L"1") CloseElevated(denied);
    return ERROR_SUCCESS;
}

// Execute sequence (immediate): the same for installs without UI, without prompting.
extern "C" __declspec(dllexport) UINT WINAPI CloseRunningApps(MSIHANDLE install) {
    CloseLockers(Property(install, L"INSTALLFOLDER"));
    return ERROR_SUCCESS;
}

// Execute sequence (deferred, elevated for all-users installs): CustomActionData is the folder.
extern "C" __declspec(dllexport) UINT WINAPI CloseRunningAppsElevated(MSIHANDLE install) {
    CloseLockers(Property(install, L"CustomActionData"));
    return ERROR_SUCCESS;
}

// Deferred, elevated; CustomActionData is [ALLUSERS]. Takes over the HKLM bindings that are free
// or belong to Windows' built-in 3D viewer.
extern "C" __declspec(dllexport) UINT WINAPI ClaimMachineBindings(MSIHANDLE install) {
    if (!ForAllUsers(install)) return ERROR_SUCCESS;
    for (const auto& binding : Bindings) {
        std::wstring current;
        const bool exists = ReadString(binding.key, nullptr, current) && !current.empty();
        if (exists && _wcsicmp(current.c_str(), binding.ours) == 0) continue;
        if (exists && _wcsicmp(current.c_str(), WindowsModel3d) != 0) continue;   // another app's
        WriteString(SavedKey, binding.saved, exists ? current : std::wstring());
        WriteString(binding.key, nullptr, binding.ours);
    }
    return ERROR_SUCCESS;
}

// Deferred, elevated, on uninstall; CustomActionData is [ALLUSERS]. Puts back what was replaced.
extern "C" __declspec(dllexport) UINT WINAPI ReleaseMachineBindings(MSIHANDLE install) {
    if (!ForAllUsers(install)) return ERROR_SUCCESS;
    for (const auto& binding : Bindings) {
        std::wstring current, saved;
        const bool hadSaved = ReadString(SavedKey, binding.saved, saved);
        if (ReadString(binding.key, nullptr, current) && _wcsicmp(current.c_str(), binding.ours) == 0) {
            if (hadSaved && !saved.empty()) WriteString(binding.key, nullptr, saved);
            else RegDeleteKeyExW(HKEY_LOCAL_MACHINE, binding.key, KEY_WOW64_64KEY, 0);
        }
        DeleteValue(SavedKey, binding.saved);
    }
    RegDeleteKeyExW(HKEY_LOCAL_MACHINE, SavedKey, KEY_WOW64_64KEY, 0);
    return ERROR_SUCCESS;
}
