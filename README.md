# Open on Cursor Monitor

A Windows 11 x64 [Windhawk](https://windhawk.net/) mod that moves new app windows to the monitor under your mouse pointer. It samples the pointer when the window appears, so it also works when you launch an app with the keyboard.

## Install

1. Open [the mod source](https://github.com/whisperers26/windhawk-open-on-cursor-monitor/raw/refs/heads/main/open-on-cursor-monitor.wh.cpp) and copy the entire file.
2. In Windhawk, choose **Home → Create a New Mod**.
3. Replace the sample code with the copied source. Select **Compile Mod** and return to Home after compilation succeeds.
4. Under **Open on Cursor Monitor → Details → Settings**, choose whether to **Auto-maximize** and save any change. Disable other automatic window placement rules while testing.

To update a local copy, open **Details → Edit**, replace the entire source, compile, and make sure the mod is enabled. If you use the standalone tests, disable the installed copy first so it won't process the same windows.

To try it with VS Code, put your pointer on another display and press **Ctrl+Shift+N** in VS Code. Opening a new tab or activating an existing window leaves it in place.

## Behavior

| Auto-maximize | What happens on launch |
| --- | --- |
| On (default) | Maximizes windows that support it. Fixed-size windows move without maximizing. |
| Off | Keeps the app's launch size or maximized state. The app or Windows supplies the saved size. |

**Only reveal taskbars on purpose** is enabled by default. With Windows taskbar auto-hide enabled, the mod filters requests before a hidden taskbar appears. Hover over its edge, open Start, or use a taskbar shortcut such as Win+T or Win+B. Opening or closing an app and receiving a notification should leave hidden taskbars hidden. A taskbar you deliberately revealed still follows Windows' normal hide delay.

This feature uses private Windows 11 taskbar symbols. It falls back to native behavior if the relevant symbols or taskbar window cannot be resolved. If a Windows update breaks edge or keyboard access, turn off this setting. Leave other taskbar reveal mods disabled while testing.

**Prevent startup taskbar flashes** is enabled by default. When a new window starts in the background, Windows can briefly reveal auto-hidden taskbars on other displays. The mod clears that window's attention request once, about 300 ms after it appears. This can also clear a deliberate startup alert. This separate option does not change global taskbar settings or clear later alerts. With auto-hide enabled, the same option handles a Windows focus issue after launching File Explorer from the main taskbar or a secondary taskbar. If closing the folder sends focus back to the main taskbar, the mod asks Windows to return focus to the previously active app. Temporary Start and Search windows do not replace the previous app. Apps with custom title bars can regain focus even if the mod skips them for placement. It skips recovery when the user switched apps, a menu is open, or the pointer is over a taskbar. Disable the option to keep the usual startup alerts and focus behavior.

The mod scales restored bounds for the destination DPI and fits oversized resizable windows to the work area. It leaves visible windows alone when enabled and ignores owned dialogs, tool windows, minimized windows and most shell surfaces. It runs in desktop Explorer and listens for window events outside the target apps.

The first placement check runs after about 100 ms. If a captioned window is still missing its frame controls or title, the mod checks again for up to three seconds from the initial appearance. The target stays on the original pointer display, even if the app briefly hides its startup window during these retries. Dragging cancels the pending move.

ChatGPT's custom title bar is supported. The mod accepts captionless, non-popup app windows with a resizable frame and both minimize and maximize controls.

When a standalone, resizable main window with minimize and maximize controls stays hidden for at least 500 ms, the mod checks the pointer again on reopen. This handles apps such as Slack, ChatGPT and UGREEN NAS without a list of executables. A long hide for another reason can also trigger placement. Brief hides, ordinary minimize and restore, and switching between open apps leave the window in place.

Be Native places its own translation popup beside the selection. The mod skips its `Translate` window on both first appearance and reopening, leaving other Be Native windows eligible.

There can be a brief flash on the original display while an app starts. An app can still override its own position later. Windows can deny placement for elevated apps such as the Windhawk editor. Borderless, untitled and custom windows may be skipped. Disabling the mod stops future moves and leaves open windows where they are.

## Test locally

With two displays and a standard Windhawk installation, run the following in PowerShell from the repository root. Disable the installed copy before testing. The test opens temporary windows and restricts event collection to its own process.

```powershell
$compiler = Join-Path $env:ProgramFiles 'Windhawk\Compiler\bin'
$env:Path = "$compiler;$env:ProgramData\Windhawk\Engine\Mods\64;$env:Path"
$test = Join-Path $env:TEMP 'open-on-cursor-monitor-test.exe'
& "$compiler\clang++.exe" -std=c++23 -target x86_64-w64-mingw32 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 test.cpp -lshcore -ldwmapi -lshell32 -o $test
if ($LASTEXITCODE -eq 0) { & $test }
```

The tests cover mixed-DPI geometry, oversized windows, custom title bars, delayed frame creation, UGREEN NAS startup and tray simulations, maximized launch and restore, fixed-size windows, tool windows, existing windows, alert handling, taskbar focus recovery, canceled actions and watcher restarts.
