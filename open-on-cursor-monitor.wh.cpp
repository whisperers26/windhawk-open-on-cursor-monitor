// ==WindhawkMod==
// @id              open-on-cursor-monitor
// @name            Open on Cursor Monitor
// @description     Open new app windows on the monitor under the pointer. Optionally maximize them.
// @version         1.0.0
// @author          whisperers26
// @github          https://github.com/whisperers26
// @homepage        https://github.com/whisperers26/windhawk-open-on-cursor-monitor
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lshcore -ldwmapi
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Open on Cursor Monitor

Place new app windows on the screen under the pointer when they first appear.
Auto-maximize is on by default. Turn it off to keep the app's usual window
size or maximized state. Oversized windows are fitted to the work area.

Existing windows, owned dialogs and tool windows are left alone. Switching
to an existing window or opening a tab does not trigger a move.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- autoMaximize: true
  $name: Auto-maximize
  $description: Maximize new windows that support it. Turn off to keep the app's normal launch size and state.
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <dwmapi.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <atomic>
#include <unordered_map>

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
        (style & WS_CAPTION) != WS_CAPTION || !(style & WS_SYSMENU))
        return false;

    wchar_t name[128];
    if (!GetClassName(hwnd, name, ARRAYSIZE(name))) return false;
    for (auto skip : {L"#32770", L"Windows.UI.Core.CoreWindow", L"Shell_TrayWnd",
                      L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW"}) {
        if (!lstrcmpi(name, skip)) return false;
    }
    DWORD cloaked = 0;
    DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    return !cloaked && GetWindowTextLength(hwnd) > 0;
}

void Place(HWND hwnd, HMONITOR target, bool autoMaximize) {
    if (!AppWindow(hwnd)) return;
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
    wp.showCmd = maximize ? SW_SHOWMAXIMIZED : SW_SHOWNOACTIVATE;
    SetWindowPlacement(hwnd, &wp);
}
}  // namespace
