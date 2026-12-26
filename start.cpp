#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;
static bool launch(const fs::path& exe) {
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",exe.c_str(),nullptr,nullptr,SW_SHOWNORMAL)) > 32;
}
static bool stopBar(const fs::path& exe) {
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpFile = exe.c_str();
    info.lpParameters = L"--quit";
    info.nShow = SW_HIDE;
    if (!ShellExecuteExW(&info) || !info.hProcess) return false;
    bool ended = WaitForSingleObject(info.hProcess, 15000) == WAIT_OBJECT_0;
    CloseHandle(info.hProcess);
    if (!ended || FindWindowW(L"SmoothShell", L"Smooth")) return false;
    for (auto cls : {L"SmoothAjazzBatteryTrayWindow", L"SmoothRazerBarracudaTrayWindow"}) {
        if (HWND window = FindWindowW(cls, nullptr)) {
            if (!SendMessageTimeoutW(window, WM_CLOSE, 0, 0, SMTO_ABORTIFHUNG, 3000, nullptr)) return false;
        }
    }
    return true;
}

int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR args,int) {
    wchar_t path[32768],local[32768];
    if (!GetModuleFileNameW(nullptr,path,32768) || !GetEnvironmentVariableW(L"LOCALAPPDATA",local,32768)) return 1;
    auto root = fs::path(path).parent_path();
    auto shell = fs::path(local)/L"Programs/Smooth/smooth.exe";
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\SmoothBatteriesLauncher");
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    bool toggle = wcscmp(args, L"--toggle") == 0;
    if (toggle && FindWindowW(L"SmoothShell", L"Smooth"))
        return stopBar(shell) ? 0 : 1;
    if (!FindWindowW(L"SmoothShell", L"Smooth")) {
        if (!launch(shell)) return 1;
    }
    if (!FindWindowW(L"SmoothAjazzBatteryTrayWindow",nullptr) &&
        !launch(root/L"ajazz_power_control/SmoothAjazzBatteryTray.exe")) return 1;
    if (!FindWindowW(L"SmoothRazerBarracudaTrayWindow",nullptr) &&
        !launch(root/L"Razer-Barracuda-X-Power-Comtrol/SmoothRazerBarracudaTray.exe")) return 1;
    if (toggle) {
        for (int i = 0; i < 100; ++i) {
            if (FindWindowW(L"SmoothShell", L"Smooth")) return 0;
            Sleep(100);
        }
        return 1;
    }
    return 0;
}
