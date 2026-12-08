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
    C --> D["User clicks native System Tray -> Eject Device"]
    D --> E{"Has drive letter<br/>(e.g. E:)?"}
    E -->|No (MTP phone / audio / eGPU)| F["Pass straight through to native stobject.dll untouched"]
    E -->|Yes (USB storage)| G["Intercept click & return 0 (blocks broken veto dialog)"]
    G --> H["Worker thread (~40ms):<br/>FlushFileBuffers -> LOCK -> DISMOUNT -> EJECT_MEDIA"]
    H --> I["Fire async on-demand SYSTEM task (zero idle process):<br/>dismount hidden partitions + CM_Request_Device_EjectW"]
    H --> J["Instant (<0.1s) native Windows toast with real PnP name<br/>(e.g. 'USB Mass Storage Device' is now safe to remove)"]
    I --> K["USB powered off (CM_PROB_HELD_FOR_EJECT)<br/>+ drive letter & tray icon completely removed"]
```

Key architectural highlights:
1. **Non-invasive COM Proxy**: Registered solely under `HKCU\Software\Classes\CLSID\{68ddbb56-9d1d-4fd9-89c5-c0da2a625392}\InProcServer32`, forwarding all COM calls directly to the genuine `C:\Windows\System32\stobject.dll`.
2. **Update-Proof Dynamic IAT Hooking**: Parses `stobject.dll`'s PE Delay-Import and Import directories in memory by symbol name (`USER32.dll!TrackPopupMenu`, `SHELL32.dll!Shell_NotifyIconW`) — **zero hardcoded RVAs**.
3. **Safe Pass-Through for Non-Storage Devices**: Only intercepts items with mounted drive letters; MTP phones, USB audio devices, docks, and eGPUs are passed untouched to native Windows.
4. **Instant Feedback + Thorough Async Power-Off**: Flushes caches, locks, dismounts, and ejects media in ~40ms, immediately displaying the native Windows safe-removal notification (dynamically reading `CM_DRP_FRIENDLYNAME` / `CM_DRP_DEVICEDESC`), while a triggerless on-demand `SYSTEM` scheduled task (`\UsbTrayEjectFixHelper`) asynchronously dismounts any hidden partitions and completes `CM_Request_Device_EjectW` with zero UAC prompt and zero idle background process.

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

- **Tested only on 64-bit Windows 11 LTSC 2024 (Build 26100.9974)**; compatibility with other Windows 10 / 11 versions is not guaranteed.
- Because the DLL loads into `explorer.exe` via COM proxy and hooks `stobject.dll`'s tray menu, some antivirus heuristics may flag unsigned binaries. Reviewing [`src/UsbTrayEjectFix.c`](src/UsbTrayEjectFix.c) and compiling locally is always recommended.
- `FlushFileBuffers` is always executed before locking/dismounting any volume to ensure all dirty write caches are safely committed to flash memory.

## License

[MIT](LICENSE)
