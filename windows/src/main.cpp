#include "panel_win.hpp"
#include "vault_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <gdiplus.h>

#include <cstdlib>
#include <cwchar>

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool start_minimized = false;
    uint32_t watchdog_pid = 0;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (wcscmp(argv[i], L"--minimized") == 0) {
                start_minimized = true;
            } else if (wcscmp(argv[i], L"--watchdog") == 0 && i + 1 < argc) {
                watchdog_pid = static_cast<uint32_t>(wcstoul(argv[++i], nullptr, 10));
            }
        }
        LocalFree(argv);
    }

    if (watchdog_pid != 0) {
        return premote::VaultStore::run_watchdog_mode(watchdog_pid);
    }

    // Single-instance guard: bring existing PRemote window forward
    HANDLE single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\PRemoteWindowsSingleInstance_v1");
    if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"PRemoteTitaniumWindowClass", L"PRemote");
        if (existing) {
            PostMessageW(existing, WM_APP + 3, 0, 0);
        }
        CloseHandle(single_mutex);
        return 0;
    }

    // Enable Per-Monitor DPI v2 dynamically on Win10 1703+ / Win11
    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (auto fn = reinterpret_cast<SetDpiCtxFn>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")))) {
        fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    } else {
        SetProcessDPIAware();
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    Gdiplus::GdiplusStartupInput gdip_in;
    ULONG_PTR gdip_token = 0;
    Gdiplus::GdiplusStartup(&gdip_token, &gdip_in, nullptr);

    {
        premote::HostWin host;
        premote::PanelWindow panel(host);
        if (panel.create(hInstance, start_minimized)) {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }

    Gdiplus::GdiplusShutdown(gdip_token);
    CoUninitialize();
    if (single_mutex) CloseHandle(single_mutex);
    return 0;
}
