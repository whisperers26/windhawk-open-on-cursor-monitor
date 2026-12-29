// Standalone integration test. Restrict events to this process's disposable
// windows, even if the user opens other applications while the test runs.
#include <windows.h>
#include <cstdio>
#include <vector>

static HWINEVENTHOOK TestHook(DWORD lo, DWORD hi, HMODULE mod, WINEVENTPROC cb,
                              DWORD, DWORD tid, DWORD flags) {
    return SetWinEventHook(lo, hi, mod, cb, GetCurrentProcessId(), tid, flags);
}
static int setting = 1;
static int Wh_GetIntSetting(PCWSTR) { return setting; }
#define SetWinEventHook TestHook
#define GetShellWindow() nullptr
#include "open-on-cursor-monitor.wh.cpp"
#undef GetShellWindow
#undef SetWinEventHook

static int failures;
static void Check(bool pass, const char* what) {
    printf("%s %s\n", pass ? "PASS" : "FAIL", what);
    failures += !pass;
}

static void Pump(int ms = 400) {
    auto until = GetTickCount64() + ms;
    do {
        MSG msg;
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        Sleep(5);
    } while (GetTickCount64() < until);
}

static BOOL CALLBACK Collect(HMONITOR m, HDC, RECT*, LPARAM list) {
    reinterpret_cast<std::vector<HMONITOR>*>(list)->push_back(m);
    return TRUE;
}

int main() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Display big{{0, 0, 3840, 2160}, 192}, small{{-2560, 0, 0, 1440}, 144};
    auto fit = FitWindow({0, 0, 1200, 800}, big, small, true);
    Check(fit.left == -2560 && fit.right == -1660 && fit.bottom == 600, "mixed DPI");
    fit = FitWindow({0, 0, 3800, 2100}, big, small, true);
    Check(EqualRect(&fit, &small.work), "oversized window fits smaller monitor");

    POINT pointer;
    GetCursorPos(&pointer);
    auto dest = MonitorFromPoint(pointer, MONITOR_DEFAULTTONEAREST);
    std::vector<HMONITOR> monitors;
    EnumDisplayMonitors(nullptr, nullptr, Collect, reinterpret_cast<LPARAM>(&monitors));
    if (monitors.size() < 2) return 2;
    auto src = monitors[0] == dest ? monitors[1] : monitors[0];
    MONITORINFO info{sizeof(info)};
    GetMonitorInfo(src, &info);
    auto x = info.rcWork.left + 70, y = info.rcWork.top + 70;
    WNDCLASS wc{};
    wc.lpfnWndProc = DefWindowProc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.lpszClassName = L"CursorPlacementTest";
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    RegisterClass(&wc);
    auto open = [&](int show, DWORD ex = 0, DWORD style = WS_OVERLAPPEDWINDOW) {
        auto h = CreateWindowEx(ex, wc.lpszClassName, L"Window placement test",
                                style, x, y, 800, 600, nullptr, nullptr, wc.hInstance, nullptr);
        ShowWindow(h, show);
        Pump();
        return h;
    };
    auto screen = [](HWND h) { return MonitorFromWindow(h, MONITOR_DEFAULTTONULL); };
    auto existing = open(SW_SHOWNORMAL);
    if (!Wh_ModInit()) return 3;
    Pump(150);
    auto h = open(SW_SHOWNORMAL);
    Check(screen(h) == dest && IsZoomed(h), "default maximizes on pointer display");
    ShowWindow(h, SW_RESTORE);
    Pump(100);
    Check(screen(h) == dest && !IsZoomed(h), "restore stays on destination");
    DestroyWindow(h);
    h = open(SW_SHOWNORMAL, WS_EX_TOOLWINDOW);
    Check(screen(h) == src && !IsZoomed(h), "tool window ignored");
    DestroyWindow(h);
    h = open(SW_SHOWNORMAL, 0, WS_CAPTION | WS_SYSMENU);
    Check(screen(h) == dest && !IsZoomed(h), "fixed-size window moves without maximize");
    DestroyWindow(h);
    // VS Code uses a custom title bar with no WS_SYSMENU.
    h = open(SW_SHOWNORMAL, WS_EX_WINDOWEDGE,
             WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    Check(screen(h) == dest && IsZoomed(h), "custom title bar without system menu");
    DestroyWindow(h);
    setting = 0;
    Wh_ModSettingsChanged();
    h = open(SW_SHOWNORMAL);
    RECT r;
    GetWindowRect(h, &r);
    Display a, b;
    ReadDisplay(src, a);
    ReadDisplay(dest, b);
    Check(screen(h) == dest && !IsZoomed(h) &&
          abs(r.right-r.left-MulDiv(800,b.dpi,a.dpi)) <= 2 &&
          abs(r.bottom-r.top-MulDiv(600,b.dpi,a.dpi)) <= 2, "off preserves size");
    SetWindowPos(h, nullptr, x, y, 800, 600, SWP_NOZORDER);
    ShowWindow(h, SW_HIDE);
    ShowWindow(h, SW_SHOW);
    Pump();
    Check(screen(h) == src, "re-show does not move");
    DestroyWindow(h);
    h = open(SW_SHOWMAXIMIZED);
    Check(screen(h) == dest && IsZoomed(h), "off preserves maximized launch");
    DestroyWindow(h);
    Check(screen(existing) == src && !IsZoomed(existing), "existing window untouched");
    DestroyWindow(existing);
    Wh_ModUninit();
    return failures != 0;
}
