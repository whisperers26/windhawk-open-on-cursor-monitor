// ==WindhawkMod==
// @id              open-on-cursor-monitor
// @name            Open on Cursor Monitor
// @description     Open new app windows on the monitor under the pointer. Optionally maximize them.
// @version         1.1.2
// @author          whisperers26
// @github          https://github.com/whisperers26
// @homepage        https://github.com/whisperers26/windhawk-open-on-cursor-monitor
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lshcore -ldwmapi -lshell32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Open on Cursor Monitor

Place new app windows on the screen under the pointer when they first appear.
Auto-maximize is on by default. Turn it off to keep the app's usual window
size or maximized state. Oversized windows are fitted to the work area.

Existing windows, owned dialogs and tool windows are left alone. Switching
to an existing window or opening a tab does not trigger a move.

Prevent startup taskbar flashes is on by default. It clears the first
attention request of a new background window once, shortly after launch.
It also returns focus to the preceding app if closing File Explorer launched
from any taskbar leaves the primary auto-hidden taskbar focused.
Turn this off to retain Windows' usual focus handling and startup alerts.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- autoMaximize: true
  $name: Auto-maximize
  $description: Maximize new windows that support it. Turn off to keep the app's normal launch size and state.
- quietStartup: true
  $name: Prevent startup taskbar flashes
  $description: Clear initial background alerts and recover focus if closing Explorer leaves the main auto-hidden taskbar focused. Later alerts are unaffected.
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <vector>

namespace {
struct Display {
    RECT work;
    UINT dpi;
};

bool ReadDisplay(HMONITOR monitor, Display& out) {
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfo(monitor, &info)) return false;

    // WINDOWPLACEMENT uses workspace coordinates for non-tool windows.
    out.work = info.rcWork;
    OffsetRect(&out.work, info.rcMonitor.left - info.rcWork.left,
               info.rcMonitor.top - info.rcWork.top);
    UINT y;
    if (FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &out.dpi, &y)))
        out.dpi = 96;
    return true;
}

RECT FitWindow(RECT rect, const Display& from, const Display& to, bool resizable) {
    // Preserve the size in logical units and the relative position in the
    // available travel range. A window against an edge stays against that edge.
    auto fit = [&](LONG& start, LONG& end, LONG a, LONG b, LONG c, LONG d) {
        LONG size = end - start;
        LONG travel = b - a - size;
        LONG scaled = MulDiv(size, to.dpi, from.dpi);
        if (resizable) scaled = std::min(scaled, d - c);
        LONG room = std::max(0L, d - c - scaled);
        LONG offset = travel > 0
            ? MulDiv(std::clamp(start - a, 0L, travel), room, travel)
            : room / 2;
        start = c + offset;
        end = start + scaled;
    };
    fit(rect.left, rect.right, from.work.left, from.work.right,
        to.work.left, to.work.right);
    fit(rect.top, rect.bottom, from.work.top, from.work.bottom,
        to.work.top, to.work.bottom);
    return rect;
}
}  // namespace

namespace {
bool AppWindow(HWND hwnd) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) ||
        GetAncestor(hwnd, GA_ROOT) != hwnd || GetWindow(hwnd, GW_OWNER))
        return false;
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    LONG_PTR ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
    if ((style & WS_CHILD) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) ||
        (style & WS_CAPTION) != WS_CAPTION ||
        !(style & (WS_SYSMENU | WS_THICKFRAME)))
        return false;

    wchar_t name[128];
    if (!GetClassName(hwnd, name, ARRAYSIZE(name))) return false;
    for (auto skip : {L"#32770", L"Windows.UI.Core.CoreWindow", L"Shell_TrayWnd",
                      L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW"}) {
        if (!lstrcmpi(name, skip)) return false;
    }
    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    // GetWindowTextLength synchronously messages windows owned by Explorer
    // when running inside Explorer. Avoid blocking the watcher on its host.
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    return !cloaked && (pid == GetCurrentProcessId() || GetWindowTextLength(hwnd) > 0);
}

struct SizeCheck {
    RECT expected;
    UINT srcDpi;
    UINT destDpi;
};

void CorrectDoubleScaling(HWND hwnd, HMONITOR target, const SizeCheck& check) {
    if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) != target ||
        !IsWindowVisible(hwnd) || IsIconic(hwnd)) return;
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (!GetWindowPlacement(hwnd, &wp)) return;
    RECT r = wp.rcNormalPosition;
    const RECT& wanted = check.expected;
    auto scaledTwice = [&](LONG actual, LONG expected) {
        return abs(actual - expected) > 3 &&
               abs(actual - MulDiv(expected, check.destDpi, check.srcDpi)) <= 3;
    };
    // Electron may apply WM_DPICHANGED on top of the move. Only correct
    // the exact extra DPI ratio, never an unrelated app or user resize.
    if (!scaledTwice(r.right - r.left, wanted.right - wanted.left) ||
        !scaledTwice(r.bottom - r.top, wanted.bottom - wanted.top)) return;
    wp.rcNormalPosition = wanted;
    wp.flags = WPF_ASYNCWINDOWPLACEMENT;
    wp.showCmd = IsZoomed(hwnd) ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE;
    SetWindowPlacement(hwnd, &wp);
}

void Place(HWND hwnd, HMONITOR target, bool autoMaximize, SizeCheck& check) {
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (!GetWindowPlacement(hwnd, &wp) || IsRectEmpty(&wp.rcNormalPosition)) return;

    const auto current = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    const auto style = GetWindowLongPtr(hwnd, GWL_STYLE);
    const bool wasMax = IsZoomed(hwnd);
    const bool maximize = wasMax || (autoMaximize && (style & WS_MAXIMIZEBOX));
    if (current == target) {
        if (maximize && !wasMax) ShowWindowAsync(hwnd, SW_MAXIMIZE);
        return;
    }

    Display from, to;
    if (!ReadDisplay(current, from) || !ReadDisplay(target, to)) return;
    wp.rcNormalPosition = FitWindow(wp.rcNormalPosition, from, to,
                                    (style & WS_THICKFRAME) != 0);
    wp.flags = WPF_ASYNCWINDOWPLACEMENT;
    wp.ptMaxPosition = {-1, -1};
    if (wasMax) {
        // Changing only the restore rectangle leaves a maximized window on
        // the old screen. Move its live bounds first without restoring it.
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfo(target, &mi)) return;
        const int padding = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, to.dpi);
        RECT bounds = mi.rcWork;
        InflateRect(&bounds, GetSystemMetricsForDpi(SM_CXSIZEFRAME, to.dpi) + padding,
                    GetSystemMetricsForDpi(SM_CYSIZEFRAME, to.dpi) + padding);
        if (!SetWindowPos(hwnd, nullptr, bounds.left, bounds.top,
                          bounds.right - bounds.left, bounds.bottom - bounds.top,
                          SWP_ASYNCWINDOWPOS | SWP_NOZORDER | SWP_NOACTIVATE |
                              SWP_NOOWNERZORDER)) return;
    }
    wp.showCmd = maximize ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE;
    if (!SetWindowPlacement(hwnd, &wp)) return;
    if (!wasMax && from.dpi != to.dpi)
        check = {wp.rcNormalPosition, from.dpi, to.dpi};
}
}  // namespace

namespace {
std::atomic<bool> autoMaximize{true};
std::atomic<bool> quietStartup{true};
HANDLE worker;
HANDLE stopEvent;

struct Pending {
    DWORD pid;
    HMONITOR monitor;
    ULONGLONG due;
    DWORD shownAt;
    SizeCheck check{};
    bool followUp = false;
};

// Only the event thread accesses this state. A null monitor marks a window
// we've already handled. A destroy event releases the entry for handle reuse.
std::unordered_map<HWND, Pending> seen;
UINT_PTR timer;
constexpr UINT settleMs = 100;

// A click on any taskbar can make the primary Shell_TrayWnd briefly take
// focus. Windows can select it again after the folder closes. Track only
// that transition, never an arbitrary focus change or minimize.
struct FolderLaunch {
    HWND previous{};
    DWORD previousPid{};
    HWND tray{};
    HWND folder{};
    DWORD launched{};
    DWORD returned{};

    void Foreground(HWND hwnd, DWORD pid, DWORD time, bool primaryTray,
                    bool onTaskbar, bool isFolder) {
        if (!hwnd) return;
        if (primaryTray && onTaskbar && previous) {
            tray = hwnd;
            folder = nullptr;
            launched = time;
            returned = 0;
        } else if (hwnd == tray) {
            if (folder && !returned) returned = time;
        } else if (tray && isFolder && !folder && time - launched <= 2500) {
            folder = hwnd;
        } else if (hwnd != folder || returned) {
            *this = {};
            if (!primaryTray) {
                previous = hwnd;
                previousPid = pid;
            }
        }
    }

    bool Closed(HWND hwnd, DWORD time) const {
        return hwnd == folder && returned && time - returned <= 500;
    }
};

FolderLaunch launch;

bool HasClass(HWND hwnd, PCWSTR wanted) {
    wchar_t name[64];
    return hwnd && GetClassName(hwnd, name, ARRAYSIZE(name)) && !lstrcmpi(name, wanted);
}

bool OnTaskbar(HWND primary, HWND hit) {
    return hit && (hit == primary || HasClass(hit, L"Shell_SecondaryTrayWnd"));
}

HWND PointerRoot() {
    POINT p;
    return GetCursorPos(&p) ? GetAncestor(WindowFromPoint(p), GA_ROOT) : nullptr;
}

void CALLBACK TrackFocus(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD time) {
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(hwnd, &pid)) return;
    bool primary = HasClass(hwnd, L"Shell_TrayWnd");
    launch.Foreground(hwnd, pid, time, primary,
                      primary && OnTaskbar(hwnd, PointerRoot()),
                      HasClass(hwnd, L"CabinetWClass"));
}

void FolderDestroyed(HWND hwnd, DWORD time) {
    if (hwnd == launch.previous) {
        launch = {};
        return;
    }
    if (hwnd != launch.folder) return;
    const FolderLaunch closed = launch;
    launch = {};
    if (!closed.Closed(hwnd, time) || !quietStartup.load() ||
        GetTickCount() - time > 500 || GetForegroundWindow() != closed.tray)
        return;

    DWORD pid;
    if (!GetWindowThreadProcessId(closed.previous, &pid) || pid != closed.previousPid ||
        !IsWindowEnabled(closed.previous) ||
        (!AppWindow(closed.previous) && closed.previous != GetShellWindow()) ||
        IsHungAppWindow(closed.previous)) return;
    APPBARDATA bar{sizeof(bar)};
    if (!(SHAppBarMessage(ABM_GETSTATE, &bar) & ABS_AUTOHIDE)) return;

    // Leave keyboard navigation, menus and intentional taskbar clicks alone.
    GUITHREADINFO gui{sizeof(gui)};
    HWND hit = PointerRoot();
    if (!hit || OnTaskbar(closed.tray, hit) ||
        !GetGUIThreadInfo(0, &gui) || gui.hwndActive != closed.tray ||
        gui.hwndCapture || gui.hwndMenuOwner || gui.hwndMoveSize ||
        (gui.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)))
        return;
    if (GetForegroundWindow() == closed.tray &&
        GetWindowThreadProcessId(closed.previous, &pid) && pid == closed.previousPid)
        SetForegroundWindow(closed.previous);
}

BOOL CALLBACK Remember(HWND hwnd, LPARAM) {
    if (IsWindowVisible(hwnd)) seen.try_emplace(hwnd, Pending{});
    return TRUE;
}

void CALLBACK OnEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object,
                      LONG child, DWORD, DWORD eventTime) {
    if (!hwnd) return;
    if (event != EVENT_SYSTEM_MOVESIZESTART &&
        (object != OBJID_WINDOW || child != CHILDID_SELF)) return;
    if (event == EVENT_SYSTEM_MOVESIZESTART || event == EVENT_OBJECT_HIDE) {
        if (auto it = seen.find(hwnd); it != seen.end()) it->second.monitor = nullptr;
        return;
    }
    if (event == EVENT_OBJECT_DESTROY) {
        seen.erase(hwnd);
        FolderDestroyed(hwnd, eventTime);
        return;
    }
    if (seen.contains(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd ||
        GetWindow(hwnd, GW_OWNER)) return;

    POINT point;
    DWORD pid;
    if (!GetWindowThreadProcessId(hwnd, &pid) || !GetCursorPos(&point)) return;
    auto target = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    seen.emplace(hwnd, Pending{pid, target, GetTickCount64() + settleMs, eventTime});
    if (!timer) timer = SetTimer(nullptr, 0, 25, nullptr);
}

void ProcessPending() {
    // Window APIs can dispatch more accessibility events on this thread.
    // Do not keep map iterators or references across those calls.
    const auto now = GetTickCount64();
    std::vector<HWND> ready;
    for (const auto& [hwnd, entry] : seen) {
        if (entry.monitor && entry.due <= now) ready.push_back(hwnd);
    }
    for (HWND hwnd : ready) {
        auto found = seen.find(hwnd);
        if (found == seen.end() || !found->second.monitor || found->second.due > now)
            continue;
        auto entry = found->second;
        auto target = entry.monitor;
        DWORD pid;
        // Expire delayed events after sleep or a busy shell.
        bool eligible = GetWindowThreadProcessId(hwnd, &pid) && pid == entry.pid &&
                        GetTickCount() - entry.shownAt <= 800 &&
                        AppWindow(hwnd) && !IsHungAppWindow(hwnd);
        auto current = [&]() -> Pending* {
            auto it = seen.find(hwnd);
            if (it == seen.end() || it->second.pid != entry.pid ||
                it->second.shownAt != entry.shownAt || !it->second.monitor)
                return nullptr;
            return &it->second;
        };
        if (!eligible) {
            if (auto pending = current()) pending->monitor = nullptr;
            continue;
        }
        if (!current()) continue;
        if (entry.followUp) {
            if (entry.check.srcDpi)
                CorrectDoubleScaling(hwnd, target, entry.check);
            // Windows can start flashing the taskbar after a background
            // launch. Stop just this window's initial request, once.
            if (quietStartup.load() && current() && GetForegroundWindow() != hwnd) {
                FLASHWINFO stop{sizeof(stop), hwnd, FLASHW_STOP, 0, 0};
                FlashWindowEx(&stop);
            }
        } else {
            Place(hwnd, target, autoMaximize.load(), entry.check);
            if (entry.check.srcDpi || quietStartup.load()) {
                entry.followUp = true;
                entry.due = now + 200;
                if (auto pending = current()) *pending = entry;
                continue;
            }
        }
        if (auto pending = current()) pending->monitor = nullptr;
    }
    if (std::none_of(seen.begin(), seen.end(),
                     [](const auto& item) { return item.second.monitor != nullptr; })) {
        KillTimer(nullptr, timer);
        timer = 0;
    }
}

DWORD WINAPI Watch(void*) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto windows = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE,
                                   nullptr, OnEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    auto drag = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZESTART,
                                nullptr, OnEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    auto focus = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                                 nullptr, TrackFocus, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (windows && drag) {
        TrackFocus(nullptr, 0, GetForegroundWindow(), 0, 0, 0, GetTickCount());
        EnumWindows(Remember, 0);
        while (MsgWaitForMultipleObjects(1, &stopEvent, FALSE, INFINITE, QS_ALLINPUT)
               == WAIT_OBJECT_0 + 1) {
            MSG msg;
            while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_TIMER && !msg.hwnd && msg.wParam == timer)
                    ProcessPending();
                else
                    DispatchMessage(&msg);
            }
        }
    }
    if (timer) KillTimer(nullptr, timer);
    timer = 0;
    if (focus) UnhookWinEvent(focus);
    launch = {};
    if (drag) UnhookWinEvent(drag);
    if (windows) UnhookWinEvent(windows);
    seen.clear();
    return 0;
}
}  // namespace

void Wh_ModSettingsChanged() {
    autoMaximize = Wh_GetIntSetting(L"autoMaximize") != 0;
    quietStartup = Wh_GetIntSetting(L"quietStartup") != 0;
}

BOOL Wh_ModInit() {
    // File Explorer can also run folder windows in separate processes.
    DWORD shellPid = 0;
    if (GetWindowThreadProcessId(GetShellWindow(), &shellPid) &&
        shellPid != GetCurrentProcessId()) return FALSE;
    Wh_ModSettingsChanged();
    stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) return FALSE;
    worker = CreateThread(nullptr, 0, Watch, nullptr, 0, nullptr);
    if (!worker) CloseHandle(stopEvent);
    return worker != nullptr;
}

void Wh_ModUninit() {
    SetEvent(stopEvent);
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    CloseHandle(stopEvent);
}
