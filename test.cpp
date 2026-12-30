// Standalone integration test. Restrict events to this process's disposable
// windows, even if the user opens other applications while the test runs.
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <vector>
#include <atomic>

static HWINEVENTHOOK TestHook(DWORD lo, DWORD hi, HMODULE mod, WINEVENTPROC cb,
                              DWORD, DWORD tid, DWORD flags) {
    return SetWinEventHook(lo, hi, mod, cb, GetCurrentProcessId(), tid, flags);
}
static int setting = 1;
static int quiet = 1;
static int Wh_GetIntSetting(PCWSTR key) {
    return lstrcmpW(key, L"quietStartup") == 0 ? quiet : setting;
}
// Never change a real taskbar alert during the tests.
static std::atomic<int> stops;
static std::atomic<HWND> stopped;
static BOOL ObserveFlash(FLASHWINFO* info) {
    if (info->dwFlags == FLASHW_STOP) {
        stopped = info->hwnd;
        ++stops;
    }
    return FALSE;
}
static POINT pointer;
static BOOL TestPointer(POINT* pt) { *pt = pointer; return TRUE; }
#define GetCursorPos TestPointer
// Drive the shell guards with a synthetic foreground and record requests.
static HWND foreground, requested;
static GUITHREADINFO focusInfo{sizeof(focusInfo)};
static bool autoHide = true;
static HWND TestForeground() { return foreground; }
static BOOL TestActivate(HWND hwnd) { requested = hwnd; return TRUE; }
static BOOL TestGui(DWORD, GUITHREADINFO* out) { *out = focusInfo; return TRUE; }
static UINT_PTR TestBar(DWORD, APPBARDATA*) { return autoHide ? ABS_AUTOHIDE : 0; }
#define GetForegroundWindow TestForeground
#define SetForegroundWindow TestActivate
#define GetGUIThreadInfo TestGui
#define SHAppBarMessage TestBar
static HWND pointerHit;
#define WindowFromPoint(pt) pointerHit
#define FlashWindowEx ObserveFlash
#define SetWinEventHook TestHook
#define GetShellWindow() nullptr
#include "open-on-cursor-monitor.wh.cpp"
#undef GetShellWindow
#undef FlashWindowEx
#undef GetForegroundWindow
#undef SetForegroundWindow
#undef GetGUIThreadInfo
#undef SHAppBarMessage
#undef WindowFromPoint
#undef GetCursorPos
#undef SetWinEventHook

static int failures;
static void Check(bool pass, const char* what) {
    printf("%s %s\n", pass ? "PASS" : "FAIL", what);
    failures += !pass;
}

static void TestFolderClose() {
    HWND app = reinterpret_cast<HWND>(1);
    HWND tray = reinterpret_cast<HWND>(2);
    HWND folder = reinterpret_cast<HWND>(3);
    HWND other = reinterpret_cast<HWND>(4);
    FolderLaunch active{};
    // Replay a secondary taskbar click, folder focus and focus returning
    // to the primary taskbar just before the folder is destroyed.
    active.Foreground(app, 10, 0, false, false, false);
    auto initial = active;
    active.Foreground(tray, 20, 1000, true, true, false);
    active.Foreground(folder, 20, 1031, false, false, true);
    Check(!active.Closed(folder, 1100), "closing without returning to taskbar is ignored");
    auto closing = active;
    closing.Foreground(tray, 20, 4344, true, false, false);
    Check(closing.Closed(folder, 4406) && closing.previous == app &&
          closing.previousPid == 10, "secondary Explorer close remembers the original app");
    Check(!closing.Closed(other, 4406), "unrelated window destruction ignored");
    Check(!closing.Closed(folder, 5010), "late destroy does not steal focus");
    auto switched = active;
    switched.Foreground(other, 11, 2800, false, false, false);
    switched.Foreground(tray, 20, 4344, true, false, false);
    Check(!switched.Closed(folder, 4406), "switching apps disarms recovery");
    closing.Foreground(other, 11, 4350, false, false, false);
    Check(!closing.Closed(folder, 4406), "focus changed during close");
    auto primary = initial;
    primary.Foreground(tray, 20, 1000, true, OnTaskbar(tray, tray), false);
    primary.Foreground(folder, 20, 1110, false, false, true);
    primary.Foreground(tray, 20, 4735, true, false, false);
    Check(primary.Closed(folder, 4782) && primary.previous == app &&
          primary.previousPid == 10, "primary Explorer close remembers the original app");
    auto keyboard = initial;
    keyboard.Foreground(tray, 20, 1000, true, false, false);
    keyboard.Foreground(folder, 20, 1031, false, false, true);
    keyboard.Foreground(tray, 20, 4344, true, false, false);
    Check(!keyboard.Closed(folder, 4406), "taskbar focus without a pointer hit is ignored");
    active.Foreground(tray, 20, 4344, true, true, false);
    Check(!active.Closed(folder, 4406), "intentional second taskbar click ignored");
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
    TestFolderClose();
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Display big{{0, 0, 3840, 2160}, 192}, small{{-2560, 0, 0, 1440}, 144};
    auto fit = FitWindow({0, 0, 1200, 800}, big, small, true);
    Check(fit.left == -2560 && fit.right == -1660 && fit.bottom == 600, "mixed DPI");
    fit = FitWindow({0, 0, 3800, 2100}, big, small, true);
    Check(EqualRect(&fit, &small.work), "oversized window fits smaller monitor");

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
    auto open = [&](int show, DWORD ex = 0, DWORD style = WS_OVERLAPPEDWINDOW,
                    int wait = 400) {
        // Other installed copies skip untitled external windows. This test
        // owns the windows, so our in-process watcher still handles them.
        auto h = CreateWindowEx(ex, wc.lpszClassName, L"",
                                style, x, y, 800, 600, nullptr, nullptr, wc.hInstance, nullptr);
        ShowWindow(h, show);
        Pump(wait);
        return h;
    };
    auto screen = [](HWND h) { return MonitorFromWindow(h, MONITOR_DEFAULTTONULL); };
    auto existing = open(SW_SHOWNORMAL);
    HWND fakeTray = open(SW_SHOWNOACTIVATE, WS_EX_TOOLWINDOW);
    foreground = focusInfo.hwndActive = fakeTray;
    pointerHit = existing;
    auto exerciseClose = [&]() {
        HWND folder = reinterpret_cast<HWND>(1);
        DWORD now = GetTickCount();
        launch = {existing, GetCurrentProcessId(), foreground, folder, now - 2000, now - 62};
        requested = nullptr;
        FolderDestroyed(folder, now);
        return requested;
    };
    Check(exerciseClose() == existing, "close requests focus for the previous app");
    pointerHit = fakeTray;
    Check(!exerciseClose(), "pointer still over main taskbar leaves it active");
    pointerHit = existing;
    focusInfo.hwndMenuOwner = existing;
    Check(!exerciseClose(), "menu keeps focus");
    focusInfo.hwndMenuOwner = nullptr;
    focusInfo.hwndCapture = existing;
    Check(!exerciseClose(), "mouse capture keeps focus");
    focusInfo.hwndCapture = nullptr;
    autoHide = false;
    Check(!exerciseClose(), "no recovery when auto-hide is disabled");
    autoHide = true;
    quietStartup = false;
    Check(!exerciseClose(), "quiet startup opt-out also disables focus recovery");
    foreground = nullptr;
    DestroyWindow(fakeTray);
    if (!Wh_ModInit()) return 3;
    Pump(150);
    auto h = open(SW_SHOWNORMAL);
    Check(screen(h) == dest && IsZoomed(h), "default maximizes on pointer display");
    Check(stops == 1 && stopped == h, "only the new window gets a startup flash stop");
    ShowWindow(h, SW_RESTORE);
    Pump(100);
    Check(screen(h) == dest && !IsZoomed(h), "restore stays on destination");
    DestroyWindow(h);
    h = open(SW_SHOWNORMAL, WS_EX_TOOLWINDOW);
    Check(screen(h) == src && !IsZoomed(h), "tool window ignored");
    Check(stops == 1, "tool window and later alerts untouched");
    DestroyWindow(h);
    h = open(SW_SHOWNORMAL, 0, WS_CAPTION | WS_SYSMENU);
    Check(screen(h) == dest && !IsZoomed(h), "fixed-size window moves without maximize");
    DestroyWindow(h);
    // VS Code uses a custom title bar with no WS_SYSMENU.
    h = open(SW_SHOWNORMAL, WS_EX_WINDOWEDGE,
             WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    Check(screen(h) == dest && IsZoomed(h), "custom title bar without system menu");
    DestroyWindow(h);
    h = open(SW_SHOWNORMAL, 0, WS_OVERLAPPEDWINDOW, 20);
    ShowWindow(h, SW_HIDE);
    ShowWindow(h, SW_SHOWNORMAL);
    Pump();
    Check(screen(h) == src && !IsZoomed(h), "rapid hide cancels pending placement");
    DestroyWindow(h);
    int stopCount = stops.load();
    h = open(SW_SHOWNORMAL, 0, WS_OVERLAPPEDWINDOW, 20);
    DestroyWindow(h);
    Pump();
    Check(stops == stopCount, "no late action for a closed window");
    h = open(SW_SHOWNORMAL, 0, WS_OVERLAPPEDWINDOW, 20);
    NotifyWinEvent(EVENT_SYSTEM_MOVESIZESTART, h, OBJID_WINDOW, CHILDID_SELF);
    Pump();
    Check(screen(h) == src && !IsZoomed(h), "user move cancels placement");
    DestroyWindow(h);
    quiet = 0;
    int before = stops.load();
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
    ShowWindow(h, SW_RESTORE);
    Pump(100);
    GetWindowRect(h, &r);
    Check(screen(h) == dest && !IsZoomed(h) &&
          abs(r.right-r.left-MulDiv(800,b.dpi,a.dpi)) <= 2 &&
          abs(r.bottom-r.top-MulDiv(600,b.dpi,a.dpi)) <= 2,
          "maximized launch restores at the correct logical size");
    DestroyWindow(h);
    Check(screen(existing) == src && !IsZoomed(existing), "existing window untouched");
    DestroyWindow(existing);
    Check(stops == before, "disabled flash setting leaves alerts alone");
    h = open(SW_SHOWNORMAL, 0, WS_OVERLAPPEDWINDOW, 20);
    Wh_ModUninit();
    Pump(150);
    Check(screen(h) == src, "unload cancels pending timers");
    DestroyWindow(h);
    Check(Wh_ModInit(), "watcher restarts cleanly");
    Pump(120);
    h = open(SW_SHOWNORMAL);
    Check(screen(h) == dest, "placement works after restart");
    DestroyWindow(h);
    Wh_ModUninit();
    return failures != 0;
}
