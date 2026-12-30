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
static POINT alternate;
static std::atomic<bool> pointerMoved;
static BOOL TestPointer(POINT* pt) {
    *pt = pointerMoved.load() ? alternate : pointer;
    return TRUE;
}
#define GetCursorPos TestPointer
static std::atomic<PCWSTR> simulatedImage;
// Keep real test titles empty so installed watchers skip these windows.
static std::atomic<PCWSTR> simulatedTitle;
static int TestTitle(HWND hwnd, LPWSTR text, int count) {
    if (auto title = simulatedTitle.load()) {
        lstrcpynW(text, title, count);
        return lstrlenW(text);
    }
    return GetWindowTextW(hwnd, text, count);
}
#define GetWindowTextW TestTitle
static BOOL TestProcessPath(HANDLE process, DWORD flags, LPWSTR path, PDWORD length) {
    auto image = simulatedImage.load();
    if (image && GetProcessId(process) == GetCurrentProcessId()) {
        DWORD size = lstrlenW(image);
        if (*length <= size) return FALSE;
        lstrcpyW(path, image);
        *length = size;
        return TRUE;
    }
    return QueryFullProcessImageNameW(process, flags, path, length);
}
#define QueryFullProcessImageNameW TestProcessPath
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
#undef QueryFullProcessImageNameW
#undef GetWindowTextW
#undef GetCursorPos
#undef SetWinEventHook

static int failures;
static void Check(bool pass, const char* what) {
    printf("%s %s\n", pass ? "PASS" : "FAIL", what);
    failures += !pass;
}

static void TestReveal() {
    auto first = reinterpret_cast<HMONITOR>(1);
    auto second = reinterpret_cast<HMONITOR>(2);
    RECT screen{-2560, 0, 0, 1440}, hidden{-2560, 1438, 0, 1510};
    Check(AtBar({-1100,1439}, hidden, screen), "hover at the taskbar edge");
    Check(!AtBar({-1100,1450}, hidden, screen), "hidden bar cannot catch neighbouring screen");
    Check(!AllowReveal(first, false, false, 10), "automatic app reveal blocked");
    Check(AllowReveal(second, true, false, 10), "edge reveals its own display");
    Check(TaskbarKey('T') && TaskbarKey('B') && !TaskbarKey('E'), "taskbar shortcuts exclude Explorer");
    Check(AllowReveal(first, false, true, 10), "keyboard navigation allowed");
    startDisplay = second;
    startUntil = 200;
    Check(!AllowReveal(first, false, false, 20) &&
          AllowReveal(second, false, false, 20), "Start targets only its display");
    Check(!AllowReveal(second, false, false, 210), "Start permission expires");
    manualReveal = false;
    Check(AllowReveal(first, false, false, 210), "opt-out restores normal reveal");
    manualReveal = true;
    startUntil = 0;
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
    Check(IsSearchOrStartHost(L"C:\\Windows\\SystemApps\\SearchHost.exe") &&
          IsSearchOrStartHost(L"StartMenuExperienceHost.exe") &&
          !IsSearchOrStartHost(L"OtherSearchHost.exe"), "distinguish shell hosts from other apps");
    auto search = initial;
    search.Foreground(other, 30, 88875, false, false, false, true);
    search.Foreground(tray, 20, 90015, true, true, false);
    search.Foreground(folder, 20, 90047, false, false, true);
    search.Foreground(tray, 20, 91453, true, false, false);
    Check(search.Closed(folder, 91515) && search.previous == app &&
          search.previousPid == 10, "Search before secondary launch keeps the actual app");
    auto overlay = initial;
    overlay.Foreground(tray, 20, 1000, true, true, false);
    overlay.Foreground(other, 20, 1078, false, false, false, true);
    overlay.Foreground(folder, 20, 1125, false, false, true);
    overlay.Foreground(tray, 20, 2800, true, false, false);
    Check(overlay.Closed(folder, 2850) && overlay.previous == app,
          "transient shell focus between taskbar and folder does not cancel launch");
    auto changed = initial;
    changed.Foreground(other, 30, 100, false, false, false, true);
    changed.Foreground(other, 11, 500, false, false, false);
    changed.Foreground(tray, 20, 1000, true, true, false);
    changed.Foreground(folder, 20, 1125, false, false, true);
    changed.Foreground(tray, 20, 2800, true, false, false);
    Check(changed.Closed(folder, 2850) && changed.previous == other &&
          changed.previousPid == 11, "real app change after Search replaces the old target");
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
    TestReveal();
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
    alternate = {x, y};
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
    HWND custom = open(SW_SHOWNOACTIVATE, WS_EX_APPWINDOW,
                       WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
    Check(InspectWindow(custom) == WindowState::Ignore && CanRestoreFocus(custom, GetCurrentProcessId()),
          "captionless apps can regain focus without changing placement eligibility");
    Check(!CanRestoreFocus(fakeTray, GetCurrentProcessId()), "tool windows cannot regain focus");
    Check(!CanRestoreFocus(custom, GetCurrentProcessId()+1), "reject replaced process");
    ShowWindow(custom, SW_HIDE);
    Check(!CanRestoreFocus(custom, GetCurrentProcessId()), "hidden window cannot regain focus");
    DestroyWindow(custom);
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
    wc.lpszClassName = L"Window Class";
    RegisterClass(&wc);
    simulatedImage = L"C:\\Apps\\Be Native.exe";
    simulatedTitle = L"Translate";
    auto popup = open(SW_SHOWNOACTIVATE, WS_EX_APPWINDOW | WS_EX_WINDOWEDGE |
                      WS_EX_ACCEPTFILES, WS_OVERLAPPEDWINDOW | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
    Check(screen(popup) == src && !IsZoomed(popup), "Be Native translation keeps its own placement");
    ShowWindow(popup, SW_HIDE);
    Pump(600);
    ShowWindow(popup, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(popup) == src && !IsZoomed(popup), "reopened translation stays put");
    simulatedTitle = L"Settings";
    Check(InspectWindow(popup) == WindowState::Ready, "Be Native settings remain eligible");
    simulatedTitle = L"Translate";
    simulatedImage = nullptr;
    Check(InspectWindow(popup) == WindowState::Ready, "unrelated Translate window remains eligible");
    simulatedTitle = nullptr;
    DestroyWindow(popup);
    wc.lpszClassName = L"CursorPlacementTest";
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
    // UGREEN NAS first shows a caption and minimize button. About 790 ms
    // later it hides and shows the same HWND with a resizable frame.
    constexpr DWORD starting = WS_CAPTION | WS_MINIMIZEBOX;
    auto finishStartup = [](HWND window) {
        SetWindowLongPtr(window, GWL_STYLE, GetWindowLongPtr(window, GWL_STYLE) |
                         WS_THICKFRAME | WS_MAXIMIZEBOX);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOACTIVATE);
    };
    h = open(SW_SHOWNOACTIVATE, 0, starting, 790);
    Check(screen(h) == src, "initializing window stays put");
    pointerMoved = true;
    ShowWindow(h, SW_HIDE);
    finishStartup(h);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == dest && IsZoomed(h), "UGREEN startup keeps the first pointer display");
    pointerMoved = false;
    DestroyWindow(h);
    h = open(SW_SHOWNOACTIVATE, 0, starting, 180);
    NotifyWinEvent(EVENT_SYSTEM_MOVESIZESTART, h, OBJID_WINDOW, CHILDID_SELF);
    Pump(50);
    finishStartup(h);
    Pump();
    Check(screen(h) == src && !IsZoomed(h), "drag cancels startup retries");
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
    wc.lpszClassName = L"Chrome_WidgetWin_1";
    RegisterClass(&wc);
    // Windows adds WS_CAPTION at creation for non-popup windows. Strip
    // it before showing the window to match ChatGPT's custom frame.
    constexpr DWORD chatFrame = WS_CLIPSIBLINGS | WS_CLIPCHILDREN |
                                WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    h = open(SW_HIDE, WS_EX_APPWINDOW | WS_EX_WINDOWEDGE | WS_EX_NOREDIRECTIONBITMAP);
    SetWindowLongPtr(h, GWL_STYLE, chatFrame);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == dest && !IsZoomed(h), "ChatGPT frame moves with maximize off");
    ShowWindow(h, SW_HIDE);
    Pump(600);
    pointerMoved = true;
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == src, "ChatGPT tray reopen samples the current pointer");
    ShowWindow(h, SW_SHOWMINNOACTIVE);
    Pump(150);
    pointerMoved = false;
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == src, "ChatGPT minimize and restore stays put");
    SetWindowLongPtr(h, GWL_STYLE, chatFrame | WS_VISIBLE | WS_POPUP);
    Check(InspectWindow(h) == WindowState::Ignore, "captionless popup ignored");
    SetWindowLongPtr(h, GWL_STYLE, (chatFrame | WS_VISIBLE) & ~WS_MINIMIZEBOX);
    Check(InspectWindow(h) == WindowState::Ignore, "incomplete captionless frame ignored");
    DestroyWindow(h);
    constexpr DWORD resizable = starting | WS_THICKFRAME | WS_MAXIMIZEBOX;
    h = open(SW_SHOWNOACTIVATE, 0, resizable);
    ShowWindow(h, SW_HIDE);
    Pump(150);
    pointerMoved = true;
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == dest, "brief Electron hide keeps its existing display");
    ShowWindow(h, SW_HIDE);
    Pump(600);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == src, "Slack-style frame follows the pointer after a sustained hide");
    for (bool onSource : {false, true, false}) {
        ShowWindow(h, SW_HIDE);
        Pump(600);
        pointerMoved = onSource;
        ShowWindow(h, SW_SHOWNOACTIVATE);
        Pump();
        Check(screen(h) == (onSource ? src : dest) && !IsZoomed(h),
              "UGREEN tray restore samples the current pointer");
    }
    ShowWindow(h, SW_SHOWMINNOACTIVE);
    Pump(150);
    pointerMoved = true;
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == dest, "UGREEN minimize and restore stays put");
    pointerMoved = false;
    DestroyWindow(h);
    wc.lpszClassName = L"CursorPlacementTest";
    h = open(SW_SHOWNOACTIVATE);
    ShowWindow(h, SW_HIDE);
    Pump(600);
    pointerMoved = true;
    ShowWindow(h, SW_SHOWNOACTIVATE);
    Pump();
    Check(screen(h) == src, "non-Electron main window follows pointer on reopen");
    DestroyWindow(h);
    pointerMoved = false;
    h = open(SW_SHOWNOACTIVATE, 0, starting, 950);
    finishStartup(h);
    Pump();
    Check(screen(h) == dest && !IsZoomed(h), "late frame without a second show respects maximize off");
    DestroyWindow(h);
    h = open(SW_SHOWNOACTIVATE, 0, starting, 3200);
    finishStartup(h);
    Pump();
    Check(screen(h) == src, "late frame after startup deadline is ignored");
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
