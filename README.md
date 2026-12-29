# G502 HERO DPI (`g502dpi.exe`)

A tiny (~126 KB), classic plain-text Win32 utility for configuring onboard DPI profiles and button switching on the **wired Logitech G502 HERO** (including G502 HERO SE, USB `046D:C08B`).

No G HUB, no background services, no Electron/WebView/.NET runtime, no installer.

## What It Does

- **Up to 5 Onboard Mouse Profiles**: Enable/disable slots, name each profile (saved directly into mouse flash as UTF-16LE), set polling rate (`1000 / 500 / 250 / 125 Hz`), and configure up to **5 DPI stages** (`100–25600`, step `50`) plus **Default** and **DPI Shift (Sniper)** stages.
- **Easy Switching With Mouse Buttons**: Assign `G9` (behind wheel), `G8` (front left), `G7` (rear left), and `G6` (thumb sniper) to `Cycle Profile`, `Next/Previous Profile`, direct `Switch to Profile 1..5`, `DPI Up/Down/Cycle/Shift/Default`, or `Disabled` — plus one-click **Apply buttons to all profiles** so you never get stuck on a profile without your switch button. Custom keybinds, macros, G-Shift layers, and LED blocks are preserved untouched via full-sector read-modify-write.
- **Always Saves (Hardware Flash + Plain-Text Backup)**:
  - Every change automatically writes straight to the G502 HERO's onboard flash memory (CRC-16/CCITT-FALSE sealed, read-back verified byte-for-byte, and immediately reloaded on the mouse) and flushes before closing.
  - Only changed sectors are written to minimize flash wear.
  - Every save is also mirrored atomically to a human-readable `g502dpi.ini` file next to `g502dpi.exe` (`File -> Restore from g502dpi.ini...` restores all profiles if G HUB ever overwrites onboard memory).
- **Extremely Low Profile**:
  - Because profiles live in onboard mouse memory, you can **close the app completely** and your mouse buttons keep switching profiles and DPI in hardware with 0 RAM / 0 CPU.
  - Optional **Minimize to Tray** mode hides to a tiny numbered tray icon (`1`–`5`) that updates live whenever you press `G9` / `G7` / `G8` on the mouse, with right-click profile switching.
  - Optional `--tray` flag and `Options -> Start with Windows (Tray)` toggle.

## Quick Use on Windows

1. Close/quit Logitech G HUB (if installed) so it does not force the mouse back into Host Mode.
2. Run `g502dpi.exe`.
   - On a brand-new mouse still using factory ROM profiles, the first edit safely copies factory ROM profiles into user flash (`0x0001..0x0005`) and writes directory `0x0000` last.
3. Click profile buttons `1`–`5` to switch/edit, enter DPI values, adjust G6–G9 switching buttons, and close when done (or minimize to tray).

## Build From Source

### Linux (cross-compiling for Windows with MinGW-w64)

```bash
sudo apt-get install gcc-mingw-w64-x86-64 mingw-w64-x86-64-dev
make test   # Runs ASan/UBSan protocol & flash format unit tests
make win    # Produces build/g502dpi.exe
```

### Windows (MSYS2 MinGW-w64)

```bash
make win
```

### Windows (MSVC Developer Command Prompt)

```bat
rc /I src /fo build\resource.res src\resource.rc
cl /std:c11 /O1 /W4 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /D_WIN32_WINNT=0x0601 /Fe:build\g502dpi.exe ^
   src\onboard.c src\hidpp.c src\backup_ini.c src\hid_win.c src\main_win.c build\resource.res ^
   comctl32.lib hid.lib setupapi.lib shell32.lib advapi32.lib gdi32.lib user32.lib ole32.lib /link /SUBSYSTEM:WINDOWS
```
