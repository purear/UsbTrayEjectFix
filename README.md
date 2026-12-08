# UsbTrayEjectFix

**English** | [简体中文](README_CN.md)

> A lightweight native x64 fix for a notoriously stubborn Windows 10 / 11 bug: **an empty USB drive with zero user processes holding handles can be ejected via File Explorer's right-click Drive -> "Eject", yet the System Tray "Safely Remove Hardware and Eject Media" icon persistently fails with "This device is currently in use" (Kernel-PnP Event ID 225 / `System` PID 4 veto).**

Written in pure 64-bit C as an in-process COM proxy DLL for `explorer.exe`:
- **Zero background processes**, **zero polling scripts**, **zero external runtimes** (no PowerShell, no .NET, no third-party tray replacement apps)
- **Zero modification to Windows system files** (leaves `System32\stobject.dll` untouched and fully Windows Update safe)
- **Persists automatically across reboots and Explorer restarts** — clicking the native System Tray eject menu cleanly **flushes caches, dismounts all partitions (including hidden EFI/PE partitions), powers off the USB device (`CM_PROB_HELD_FOR_EJECT`), and removes both the drive letter and tray icon**.

---

## Background & Root Cause

Many Windows 10 / 11 (especially Windows 11 24H2) users run into this exact contradiction:

1. System-wide handle scans (Resource Monitor, Process Explorer, `NtQuerySystemInformation`) show **zero user-mode handles** referencing the USB drive.
2. Calling `FSCTL_LOCK_VOLUME` directly on the volume succeeds (`0x0`), which is why **File Explorer -> right-click drive letter -> Eject** works without complaint.
3. However, clicking the **System Tray -> Safely Remove Hardware and Eject Media -> Eject** always fails, logging `Kernel-PnP` **Event ID 225** in the System Event Log blaming **`System` (PID 4)** for vetoing `STORAGE\Volume` removal.
4. This is especially common when a USB drive contains multiple partitions (such as a hidden FAT16/EFI partition created by Ventoy or WinPE tools) or when kernel filter/UMDF/PnP states cause `IRP_MN_QUERY_REMOVE_DEVICE` to be vetoed before the volume is dismounted.

### Why the Two Eject Paths Behave Differently

| Entry Point | Underlying Kernel Path | Behavior Under This Bug |
| --- | --- | --- |
| Explorer Right-Click Drive -> Eject | `FlushFileBuffers` -> `FSCTL_LOCK_VOLUME` -> `FSCTL_DISMOUNT_VOLUME` -> `IOCTL_STORAGE_EJECT_MEDIA` | Succeeds, but leaves the USB hardware powered on with an empty drive slot |
| Native System Tray -> Eject Device | `stobject.dll` -> direct PnP tree removal (`CM_Request_Device_EjectW`) | Immediately vetoed by `System` (PID 4) with "This device is currently in use" |
| **UsbTrayEjectFix** | **Intercepts native tray menu -> runs Explorer's volume flush/lock/dismount/eject route first -> dismounts hidden partitions & completes PnP power-off** | **Drive letter gone + USB device powered off (`CM_PROB_HELD_FOR_EJECT`) + tray icon removed** |

---

## How It Works

```mermaid
flowchart TD
    A["explorer.exe starts"] --> B["Loads HKCU COM proxy<br/>{68ddbb56-9d1d-4fd9-89c5-c0da2a625392}"]
    B --> C["UsbTrayEjectFix.dll loads real System32\\stobject.dll<br/>and hooks Delay-Import IAT (TrackPopupMenu / Shell_NotifyIconW)"]
    C --> D["User clicks native System Tray -> Eject USB"]
    D --> E["Hook_TrackPopupMenu intercepts click<br/>Extracts drive letters (e.g. E:) from menu sub-items & returns 0"]
    E --> F["Worker thread runs Explorer's drive-letter eject route:<br/>FlushFileBuffers -> LOCK -> DISMOUNT -> EJECT_MEDIA"]
    F --> G["Waits 150ms, then silently calls CM_Request_Device_EjectW"]
    G -->|CR_SUCCESS| H["USB powered off + drive letter & tray icon removed"]
    G -->|Medium-IL veto / hidden partition| I["Triggers on-demand SYSTEM task (zero idle process)<br/>rundll32 UsbTrayEjectFix.dll,ElevatedEject"]
    I --> J["Dismounts hidden partitions (e.g. HarddiskVolume5)<br/>+ completes CM_Request_Device_EjectW as SYSTEM"]
    J --> H
```

Key architectural highlights:
1. **Non-invasive COM Proxy**: Registered solely under `HKCU\Software\Classes\CLSID\{68ddbb56-9d1d-4fd9-89c5-c0da2a625392}\InProcServer32`, forwarding all COM calls directly to the genuine `C:\Windows\System32\stobject.dll`.
2. **Update-Proof Dynamic IAT Hooking**: Parses `stobject.dll`'s PE Delay-Import and Import directories in memory by symbol name (`USER32.dll!TrackPopupMenu`, `SHELL32.dll!Shell_NotifyIconW`) — **zero hardcoded RVAs**.
3. **UAC-Free, Zero-Idle On-Demand Elevation**: No background daemon runs while idle. Only when Medium-IL `explorer.exe` cannot dismount a hidden partition or complete PnP removal does it invoke a triggerless `SYSTEM` scheduled task (`\UsbTrayEjectFixHelper`) that executes `ElevatedEject` and exits immediately.

---

## Repository Structure

```text
UsbTrayEjectFix/
├── README.md                  # English documentation
├── README_CN.md               # Chinese documentation
├── LICENSE                    # MIT License
├── src/
│   └── UsbTrayEjectFix.c      # Single-file pure C implementation (zero SDK dependencies)
├── scripts/
│   ├── build.bat              # One-click build script (TinyCC / MinGW-w64 / Clang / MSVC)
│   ├── install.bat            # Administrator one-click installer
│   └── uninstall.bat          # Administrator one-click uninstaller
└── dist/
    └── UsbTrayEjectFix.dll    # Prebuilt x64 Release binary
```

---

## Quick Install & Uninstall

### Install
1. Clone/download this repository (or build `dist\UsbTrayEjectFix.dll` from source).
2. Right-click [`scripts/install.bat`](scripts/install.bat) -> **Run as administrator**.
3. The installer will:
   - Copy `UsbTrayEjectFix.dll` to `C:\Windows\System32\`
   - Register the per-user `HKCU` COM proxy for `stobject.dll`
   - Register the triggerless on-demand `SYSTEM` scheduled task `\UsbTrayEjectFixHelper`
   - Restart `explorer.exe` so the fix takes effect immediately

### Uninstall
Right-click [`scripts/uninstall.bat`](scripts/uninstall.bat) -> **Run as administrator**. This cleanly removes the `HKCU` COM proxy, scheduled task, `C:\ProgramData\UsbTrayEjectFix`, and `System32\UsbTrayEjectFix.dll`, then restarts `explorer.exe`.

---

## Building from Source

[`src/UsbTrayEjectFix.c`](src/UsbTrayEjectFix.c) is a self-contained pure C file with minimal inline Win32/NT definitions, compiling cleanly with any 64-bit Windows C compiler:

```bat
:: Auto-detect compiler (tcc / gcc / clang / cl)
scripts\build.bat

:: Enable optional debug logging to %TEMP%\UsbTrayEjectFix.log
scripts\build.bat debug
```

Manual compiler commands:

- **TinyCC (x64)** (lightweight; available via `pip install tccbox`):
  ```bat
  tcc.exe -shared -o dist\UsbTrayEjectFix.dll src\UsbTrayEjectFix.c -luser32 -lkernel32
  ```
- **MinGW-w64 (GCC)**:
  ```bat
  gcc -shared -O2 -s -o dist\UsbTrayEjectFix.dll src\UsbTrayEjectFix.c -luser32 -lkernel32
  ```
- **MSVC (x64 Native Tools Command Prompt)**:
  ```bat
  cl /O2 /LD src\UsbTrayEjectFix.c /Fe:dist\UsbTrayEjectFix.dll user32.lib kernel32.lib
  ```

---

## Notes & Security

- **64-bit Windows 10 / 11 only** (x64 `explorer.exe`).
- Because the DLL loads into `explorer.exe` via COM proxy and hooks `stobject.dll`'s tray menu, some antivirus heuristics may flag unsigned binaries. Reviewing [`src/UsbTrayEjectFix.c`](src/UsbTrayEjectFix.c) and compiling locally is always recommended.
- `FlushFileBuffers` is always executed before locking/dismounting any volume to ensure all dirty write caches are safely committed to flash memory.

## License

[MIT](LICENSE)
