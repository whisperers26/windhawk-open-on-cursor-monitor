# Open on Cursor Monitor

A Windows 11 x64 [Windhawk](https://windhawk.net/) mod that moves new app windows to the monitor under your mouse pointer. It samples the pointer when the window appears, so it also works when you launch an app with the keyboard.

## Install

1. Open [the mod source](https://github.com/whisperers26/windhawk-open-on-cursor-monitor/raw/refs/heads/main/open-on-cursor-monitor.wh.cpp) and copy the entire file.
2. In Windhawk, choose **Home → Create a New Mod**.
3. Replace the sample code with the copied source. Select **Compile Mod** and return to Home after compilation succeeds.
4. Under **Open on Cursor Monitor → Details → Settings**, choose whether to **Auto-maximize** and save any change. Disable other automatic window placement rules while testing.

To try it with VS Code, put your pointer on another display and press **Ctrl+Shift+N** in VS Code. Opening a new tab or activating an existing window leaves it in place.

## Behavior

| Auto-maximize | What happens on launch |
| --- | --- |
| On (default) | Maximizes windows that support it. Fixed-size windows move without maximizing. |
| Off | Keeps the app's launch size or maximized state. The app or Windows supplies the saved size. |

The mod scales restored bounds for the destination DPI and fits oversized resizable windows to the work area. It leaves visible windows alone when enabled and ignores owned dialogs, tool windows, minimized windows and most shell surfaces. It runs in desktop Explorer and listens for window events outside the target apps.

There can be a brief flash on the original display while an app starts. Placement runs once after a short startup delay. An app can still override its own position later. Elevated, borderless, untitled and custom windows may be skipped. Disabling the mod stops future moves and leaves open windows where they are.

## Test locally

With two displays and a standard Windhawk installation, run the following in PowerShell from the repository root. Keep the pointer on one display during the test. The test opens temporary windows and restricts event collection to its own process.

```powershell
$compiler = Join-Path $env:ProgramFiles 'Windhawk\Compiler\bin'
$env:Path = "$compiler;$env:ProgramData\Windhawk\Engine\Mods\64;$env:Path"
$test = Join-Path $env:TEMP 'open-on-cursor-monitor-test.exe'
& "$compiler\clang++.exe" -std=c++23 -target x86_64-w64-mingw32 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 test.cpp -lshcore -ldwmapi -o $test
if ($LASTEXITCODE -eq 0) { & $test }
```

The tests cover mixed-DPI geometry, oversized windows, custom title bars, maximized launch and restore, fixed-size windows, tool windows, and existing windows.
