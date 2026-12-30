// ==WindhawkMod==
// @id              open-on-cursor-monitor
// @name            Open on Cursor Monitor
// @description     Open new app windows on the monitor under the pointer. Optionally maximize them.
// @version         1.2.3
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

If the app takes time to add its frame or title, the mod checks for up to
three seconds and keeps the display from the first appearance. Dragging
the window cancels placement.

Reopening a resizable main window hidden for at least 500 ms uses the
current pointer display. Be Native controls its own Translate popup.
Switching apps, restoring minimized windows and opening tabs leave them
in place. Owned dialogs and tool windows are ignored.

Only reveal taskbars on purpose is on by default. With Windows auto-hide,
use the screen edge, Start, or a taskbar shortcut such as Win+T or Win+B.
This also blocks notification-driven reveals on supported builds. Turn it
off to restore the normal Windows reveal behaviour.

Prevent startup taskbar flashes is on by default. It clears the first
attention request of a new background window once, shortly after launch.
It also returns focus to the preceding app if closing File Explorer launched
from any taskbar leaves the primary auto-hidden taskbar focused. Temporary
Start and Search windows are skipped when remembering the preceding app.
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
- manualReveal: true
  $name: Only reveal taskbars on purpose
  $description: Allow the taskbar edge, Start and taskbar shortcuts. Block automatic reveals, including app notifications. Requires Windows taskbar auto-hide.
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <optional>
#include <unordered_map>
#include <vector>
#ifdef WH_MOD
#include <windhawk_utils.h>
#endif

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
enum class WindowState { Ignore, Initializing, Ready };

constexpr DWORD resizableFrame = WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;

bool HasAppFrame(LONG_PTR style, LONG_PTR ex) {
    if ((style & WS_CAPTION) == WS_CAPTION) return true;
    // ChatGPT draws its own caption. Keep auxiliary popups excluded.
    return (ex & WS_EX_APPWINDOW) && !(style & WS_POPUP) &&
           (style & resizableFrame) == resizableFrame;
}

bool ProcessPathMatches(DWORD pid, bool (*matches)(PCWSTR));

bool IsTranslationPopup(HWND hwnd, DWORD pid) {
    // Be Native positions this window beside the selection, even though
    // it advertises a complete app frame. Leave its settings window alone.
    if (!ProcessPathMatches(pid, [](PCWSTR path) {
            const auto slash = wcsrchr(path, L'\\');
            return lstrcmpi(slash ? slash + 1 : path, L"Be Native.exe") == 0;
        })) return false;
    wchar_t title[32];
    return GetWindowTextW(hwnd, title, ARRAYSIZE(title)) && !lstrcmpW(title, L"Translate");
}

WindowState InspectWindow(HWND hwnd) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) ||
        GetAncestor(hwnd, GA_ROOT) != hwnd || GetWindow(hwnd, GW_OWNER))
        return WindowState::Ignore;
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    LONG_PTR ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
    if ((style & WS_CHILD) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) ||
        !HasAppFrame(style, ex))
        return WindowState::Ignore;

    wchar_t name[128];
    if (!GetClassName(hwnd, name, ARRAYSIZE(name))) return WindowState::Ignore;
    for (auto skip : {L"#32770", L"Windows.UI.Core.CoreWindow", L"Shell_TrayWnd",
                      L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW"}) {
        if (!lstrcmpi(name, skip)) return WindowState::Ignore;
    }
    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked) return WindowState::Ignore;
    // Some apps reuse an initially fixed splash window for their main UI.
    if (!(style & (WS_SYSMENU | WS_THICKFRAME))) return WindowState::Initializing;
    // GetWindowTextLength synchronously messages windows owned by Explorer
    // when running inside Explorer. Avoid blocking the watcher on its host.
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!lstrcmpW(name, L"Window Class") && IsTranslationPopup(hwnd, pid))
        return WindowState::Ignore;
    if (pid != GetCurrentProcessId() && !GetWindowTextLength(hwnd))
        return WindowState::Initializing;
    return WindowState::Ready;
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
// Windows asks the taskbar to unhide before sending the accessibility
// events used for placement. Make the decision at that earlier point.
std::atomic<bool> manualReveal{true};
std::atomic<ULONGLONG> shortcutUntil{};
std::atomic<ULONGLONG> startUntil{};
std::atomic<HMONITOR> startDisplay{};

bool TaskbarKey(UINT key) {
    switch (key) {
        case 'T': case 'B': case 'A': case 'N': case 'S':
        case 'W': case 'X': case 'K': case 'V': case VK_SPACE:
            return true;
        default:
            return false;
    }
}

bool AllowReveal(HMONITOR display, bool overBar, bool keyboard, ULONGLONG now) {
    return !manualReveal.load() || overBar || keyboard ||
           now < shortcutUntil.load() ||
           (now < startUntil.load() && display && display == startDisplay.load());
}

bool AtBar(POINT pt, const RECT& bar, const RECT& screen) {
    // An auto-hidden bar overlaps its display by just a few pixels.
    // The remainder can cover a neighbouring display's coordinates.
    return PtInRect(&screen, pt) && PtInRect(&bar, pt);
}

#ifdef WH_MOD
// These are private Windows 11 entry points, resolved by Windhawk for the
// installed build. If a symbol isn't available, retain native behaviour.
using UnhideFn = void WINAPI(void*, int, int);
using SecondaryProc = LRESULT WINAPI(void*, HWND, UINT, WPARAM, LPARAM);
using TrayProc = LRESULT WINAPI(void*, HWND, UINT, WPARAM, LPARAM, bool*);
using StartFn = HRESULT WINAPI(void*, int, int);
UnhideFn *nativePrimary, *nativeSecondary;
SecondaryProc* nativeSecondaryProc;
TrayProc* nativeTrayProc;
StartFn* nativeStart;
HMODULE taskbarModule, shellModule;

struct TrayBinding {
    void* object;
    HWND window;
};
// A secondary tray receives its mouse and timer messages on its UI thread.
// Bind the object to its HWND without relying on offsets in taskbar.dll.
thread_local TrayBinding bindings[16]{};

HWND SecondaryWindow(void* object) {
    for (const auto& b : bindings)
        if (b.object == object) return b.window;
    return nullptr;
}

void NoteShortcut(UINT msg, WPARAM wp, LPARAM lp) {
    if ((msg == WM_HOTKEY && (LOWORD(lp) & MOD_WIN) && TaskbarKey(HIWORD(lp))) ||
        (msg == WM_SYSCOMMAND && (wp & 0xfff0) == SC_TASKLIST)) {
        shortcutUntil = GetTickCount64() + 300;
    }
}

LRESULT WINAPI SecondaryMessage(void* self, HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    TrayBinding* empty = nullptr;
    for (auto& b : bindings) {
        if (b.object == self || b.window == window) {
            b = msg == WM_NCDESTROY ? TrayBinding{} : TrayBinding{self, window};
            empty = nullptr;
            break;
        }
        if (!empty && !b.object) empty = &b;
    }
    if (empty && msg != WM_NCDESTROY) *empty = {self, window};
    NoteShortcut(msg, wp, lp);
    return nativeSecondaryProc(self, window, msg, wp, lp);
}

LRESULT WINAPI TrayMessage(void* self, HWND window, UINT msg, WPARAM wp,
                           LPARAM lp, bool* handled) {
    NoteShortcut(msg, wp, lp);
    return nativeTrayProc(self, window, msg, wp, lp, handled);
}

HRESULT WINAPI OpeningStart(void* self, int method, int flags) {
    POINT p;
    if (GetCursorPos(&p)) {
        startDisplay = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
        startUntil = GetTickCount64() + 450;
    }
    return nativeStart(self, method, flags);
}

bool TaskbarShortcutDown() {
    auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
    if (down(VK_CONTROL) && down(VK_ESCAPE)) return true;
    if (!down(VK_LWIN) && !down(VK_RWIN)) return false;
    for (int key : {'T', 'B', 'A', 'N', 'S', 'W', 'X', 'K', 'V', ' '})
        if (down(key)) return true;
    return false;
}

bool PermitRequest(HWND bar, bool primary) {
    if (!manualReveal.load() || !bar) return true;
    const auto display = primary
        ? MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY)
        : static_cast<HMONITOR>(GetPropW(bar, L"TaskbarMonitor"));
    MONITORINFO info{sizeof(info)};
    POINT cursor;
    RECT bounds;
    if (!display || !GetMonitorInfo(display, &info) ||
        !GetWindowRect(bar, &bounds) || !GetCursorPos(&cursor)) return true;
    return AllowReveal(display, AtBar(cursor, bounds, info.rcMonitor),
                       TaskbarShortcutDown(), GetTickCount64());
}

void WINAPI RevealPrimary(void* self, int flags, int reason) {
    if (PermitRequest(FindWindow(L"Shell_TrayWnd", nullptr), true))
        nativePrimary(self, flags, reason);
}

void WINAPI RevealSecondary(void* self, int flags, int reason) {
    if (PermitRequest(SecondaryWindow(self), false))
        nativeSecondary(self, flags, reason);
}

void InstallRevealFilter() {
    taskbarModule = LoadLibraryExW(L"taskbar.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    shellModule = LoadLibraryExW(L"twinui.pcshell.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!taskbarModule || !shellModule) return;
    WindhawkUtils::SYMBOL_HOOK start[] = {
        {{L"public: virtual long __cdecl XamlLauncher::ShowStartView(enum IMMERSIVELAUNCHERSHOWMETHOD,enum IMMERSIVELAUNCHERSHOWFLAGS)"},
         &nativeStart, OpeningStart},
    };
    if (!WindhawkUtils::HookSymbols(shellModule, start, ARRAYSIZE(start))) return;
    WindhawkUtils::SYMBOL_HOOK hooks[] = {
        {{L"public: virtual __int64 __cdecl TrayUI::WndProc(struct HWND__ *,unsigned int,unsigned __int64,__int64,bool *)"},
         &nativeTrayProc, TrayMessage, true},
        {{L"private: virtual __int64 __cdecl CSecondaryTray::v_WndProc(struct HWND__ *,unsigned int,unsigned __int64,__int64)"},
         &nativeSecondaryProc, SecondaryMessage},
        {{L"public: virtual void __cdecl TrayUI::Unhide(enum TrayCommon::TrayUnhideFlags,enum TrayCommon::UnhideRequest)"},
         &nativePrimary, RevealPrimary},
        {{L"private: void __cdecl CSecondaryTray::_Unhide(enum TrayCommon::TrayUnhideFlags,enum TrayCommon::UnhideRequest)"},
         &nativeSecondary, RevealSecondary},
    };
    if (!WindhawkUtils::HookSymbols(taskbarModule, hooks, ARRAYSIZE(hooks)))
        Wh_Log(L"Taskbar reveal filter unavailable on this Windows build");
}
#endif

HANDLE worker;
HANDLE stopEvent;

struct Pending {
    DWORD pid;
    HMONITOR monitor;
    ULONGLONG due;
    DWORD shownAt;
    SizeCheck check{};
    enum Phase { FirstCheck, Initializing, FollowUp } phase = FirstCheck;
    std::optional<DWORD> hiddenAt;
};

// Only the event thread accesses this state. A null monitor marks a window
// we've already handled. A destroy event releases the entry for handle reuse.
std::unordered_map<HWND, Pending> seen;
UINT_PTR timer;
constexpr UINT settleMs = 100;
constexpr DWORD startupLimitMs = 3000;
constexpr DWORD reopenDelayMs = 500;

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
                    bool onTaskbar, bool isFolder, bool shellOverlay = false) {
        // Start and Search can take focus before the taskbar click, or
        // briefly between the click and the folder. Neither is an app to
        // reactivate, and neither should replace the app we remembered.
        if (!hwnd || shellOverlay) return;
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

bool IsSearchOrStartHost(PCWSTR path) {
    const wchar_t* slash = wcsrchr(path, L'\\');
    PCWSTR name = slash ? slash + 1 : path;
    return !lstrcmpi(name, L"SearchHost.exe") ||
           !lstrcmpi(name, L"SearchApp.exe") ||
           !lstrcmpi(name, L"StartMenuExperienceHost.exe");
}

bool ProcessPathMatches(DWORD pid, bool (*matches)(PCWSTR)) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[MAX_PATH];
    DWORD length = ARRAYSIZE(path);
    bool result = QueryFullProcessImageNameW(process, 0, path, &length) && matches(path);
    CloseHandle(process);
    return result;
}

bool IsShellOverlay(HWND hwnd, DWORD pid) {
    if (pid == GetCurrentProcessId())
        return HasClass(hwnd, L"ApplicationManager_DesktopShellWindow") ||
               HasClass(hwnd, L"XamlExplorerHostIslandWindow");
    // Ordinary UWP apps share this class. Only ignore the shell hosts.
    return HasClass(hwnd, L"Windows.UI.Core.CoreWindow") &&
           ProcessPathMatches(pid, IsSearchOrStartHost);
}

// A sustained hide of a standalone main frame is our tray heuristic.
bool IsReopenCandidate(HWND hwnd) {
    const auto style = GetWindowLongPtr(hwnd, GWL_STYLE);
    const auto ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
    DWORD cloaked = 0;
    return !(style & (WS_CHILD | WS_POPUP)) &&
           !(ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) &&
           (style & resizableFrame) == resizableFrame && HasAppFrame(style, ex) &&
           !GetWindow(hwnd, GW_OWNER) && !IsIconic(hwnd) &&
           SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
           !cloaked;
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
                      HasClass(hwnd, L"CabinetWClass"), IsShellOverlay(hwnd, pid));
}

// An app can be a valid focus target even if it has no standard caption
// and wouldn't qualify for automatic placement (e.g. a frameless editor).
bool CanRestoreFocus(HWND hwnd, DWORD expectedPid) {
    DWORD pid;
    if (!GetWindowThreadProcessId(hwnd, &pid) || pid != expectedPid ||
        !IsWindowEnabled(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
        IsHungAppWindow(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd)
        return false;
    if (hwnd == GetShellWindow()) return true;
    LONG_PTR ex = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
    if ((ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || GetWindow(hwnd, GW_OWNER))
        return false;
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    if (!(ex & WS_EX_APPWINDOW) && !(style & (WS_CAPTION | WS_THICKFRAME)))
        return false;
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
           !cloaked && !HasClass(hwnd, L"Shell_TrayWnd") &&
           !HasClass(hwnd, L"Shell_SecondaryTrayWnd") && !IsShellOverlay(hwnd, pid);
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

    if (!CanRestoreFocus(closed.previous, closed.previousPid)) return;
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
    DWORD pid;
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
        auto it = seen.find(hwnd);
        if (it == seen.end()) return;
        // A splash can briefly hide while switching to the main UI. Keep
        // its original monitor and deadline. A user drag always cancels.
        if (event == EVENT_OBJECT_HIDE && it->second.monitor &&
            it->second.phase == Pending::Initializing) return;
        it->second.monitor = nullptr;
        it->second.hiddenAt.reset();
        if (event == EVENT_OBJECT_HIDE && !IsWindowVisible(hwnd) && IsReopenCandidate(hwnd)) {
            if (auto current = seen.find(hwnd); current != seen.end())
                current->second.hiddenAt = eventTime;
        }
        return;
    }
    if (event == EVENT_OBJECT_DESTROY) {
        seen.erase(hwnd);
        FolderDestroyed(hwnd, eventTime);
        return;
    }
    if (auto it = seen.find(hwnd); it != seen.end()) {
        auto hidden = it->second.hiddenAt;
        it->second.hiddenAt.reset();
        if (!hidden || eventTime - *hidden < reopenDelayMs || !IsReopenCandidate(hwnd))
            return;
        seen.erase(hwnd);
    }
    if (GetAncestor(hwnd, GA_ROOT) != hwnd || GetWindow(hwnd, GW_OWNER)) return;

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
        // Reject stale first events and timer backlogs independently of
        // the longer deadline for windows we have actually seen starting.
        const DWORD age = GetTickCount() - entry.shownAt;
        const bool initializing = entry.phase == Pending::Initializing;
        const bool followUp = entry.phase == Pending::FollowUp;
        auto state = WindowState::Ignore;
        if (now - entry.due <= 700 &&
            (followUp || age <= (initializing ? startupLimitMs : 800)) &&
            GetWindowThreadProcessId(hwnd, &pid) && pid == entry.pid &&
            !IsHungAppWindow(hwnd)) {
            state = initializing && !IsWindowVisible(hwnd)
                ? WindowState::Initializing : InspectWindow(hwnd);
        }
        auto current = [&]() -> Pending* {
            auto it = seen.find(hwnd);
            if (it == seen.end() || it->second.pid != entry.pid ||
                it->second.shownAt != entry.shownAt || !it->second.monitor)
                return nullptr;
            return &it->second;
        };
        if (auto pending = current(); !pending) {
            continue;
        } else if (state == WindowState::Initializing && !followUp &&
                   age < startupLimitMs) {
            pending->phase = Pending::Initializing;
            pending->due = now + settleMs;
            continue;
        } else if (state != WindowState::Ready) {
            pending->monitor = nullptr;
            continue;
        } else {
            pending->phase = Pending::FollowUp;
        }
        if (followUp) {
            if (entry.check.srcDpi)
                CorrectDoubleScaling(hwnd, target, entry.check);
            // Windows can start flashing the taskbar after a background
            // launch. Stop just this window's initial request, once.
            if (age <= 800 && quietStartup.load() && current() && GetForegroundWindow() != hwnd) {
                FLASHWINFO stop{sizeof(stop), hwnd, FLASHW_STOP, 0, 0};
                FlashWindowEx(&stop);
            }
        } else {
            Place(hwnd, target, autoMaximize.load(), entry.check);
            if (entry.check.srcDpi || quietStartup.load()) {
                entry.phase = Pending::FollowUp;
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
    manualReveal = Wh_GetIntSetting(L"manualReveal") != 0;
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
    if (!worker) {
        CloseHandle(stopEvent);
        return FALSE;
    }
#ifdef WH_MOD
    InstallRevealFilter();
#endif
    return TRUE;
}

void Wh_ModUninit() {
    SetEvent(stopEvent);
    WaitForSingleObject(worker, INFINITE);
#ifdef WH_MOD
    if (shellModule) FreeLibrary(shellModule);
    if (taskbarModule) FreeLibrary(taskbarModule);
#endif
    CloseHandle(worker);
    CloseHandle(stopEvent);
}
