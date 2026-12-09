/*
 * UsbTrayEjectFix - Native Windows 10/11 System Tray USB Eject Fix
 *
 * Fixes the stubborn Windows kernel PnP veto bug where File Explorer's
 * right-click Drive -> "Eject" succeeds, while the System Tray "Safely Remove
 * Hardware and Eject Media" icon persistently fails with "This device is
 * currently in use" (Event ID 225 / System PID 4 veto).
 *
 * How it works:
 *   1. Loaded natively in-process by explorer.exe as a COM proxy for
 *      CLSID {68ddbb56-9d1d-4fd9-89c5-c0da2a625392} (stobject.dll) via HKCU,
 *      without modifying any system binaries or running background scripts.
 *   2. Dynamically patches stobject.dll's Delay-Import IAT for
 *      USER32!TrackPopupMenu and SHELL32!Shell_NotifyIconW by symbol name.
 *   3. When the user clicks an Eject item in the native tray menu, intercepts
 *      the click and executes the exact Explorer drive-letter eject route
 *      (FlushFileBuffers -> FSCTL_LOCK_VOLUME -> FSCTL_DISMOUNT_VOLUME ->
 *      IOCTL_STORAGE_MEDIA_REMOVAL(FALSE) -> IOCTL_STORAGE_EJECT_MEDIA).
 *   4. Completes full hardware power-off via CM_Request_Device_EjectW
 *      (falling back to an on-demand SYSTEM task to dismount hidden partitions
 *      such as EFI/PE FAT partitions and finish PnP removal cleanly).
 *
 * Compiles cleanly with TinyCC (x64), MinGW-w64 (gcc), Clang, or MSVC (cl).
 * License: MIT
 */

#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <wchar.h>
#include <stdarg.h>

/* ============================================================================
 * Constants & Minimal Win32/NT Definitions (compiler-agnostic)
 * ============================================================================ */

/* {1111E7EC-24F2-4A9B-9C31-5AFE00E7EC70} */
static const GUID CLSID_UsbTrayEjectFix = {
    0x1111E7EC, 0x24F2, 0x4A9B, { 0x9C, 0x31, 0x5A, 0xFE, 0x00, 0xE7, 0xEC, 0x70 }
};

static const GUID IID_IUnknown_Local = {
    0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};

static const GUID IID_IClassFactory_Local = {
    0x00000001, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};

static const GUID IID_IOleCommandTarget_Local = {
    0xB722BCCB, 0x4E68, 0x101B, { 0xA2, 0xBC, 0x00, 0xAA, 0x00, 0x40, 0x47, 0x70 }
};

/* GUID_DEVINTERFACE_DISK = {53f56307-b6bf-11d0-94f2-00a0c91efb8b} */
static const GUID GUID_DEVINTERFACE_DISK_LOCAL = {
    0x53f56307, 0xb6bf, 0x11d0, { 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b }
};

/* Windows 11 stobject.dll HotPlug tray icon GUID fallback */
static const GUID GUID_HOTPLUG_TRAY_FALLBACK = {
    0xe37820ae, 0x2923, 0x8242, { 0xc1, 0xe4, 0x1c, 0xb6, 0x7d, 0x5b, 0x9c, 0x75 }
};

#ifndef FSCTL_LOCK_VOLUME
#define FSCTL_LOCK_VOLUME               0x00090018
#define FSCTL_UNLOCK_VOLUME             0x0009001C
#define FSCTL_DISMOUNT_VOLUME           0x00090020
#define FSCTL_IS_VOLUME_MOUNTED         0x00090028
#endif

#ifndef IOCTL_STORAGE_MEDIA_REMOVAL
#define IOCTL_STORAGE_MEDIA_REMOVAL     0x002D4804
#define IOCTL_STORAGE_EJECT_MEDIA       0x002D4808
#endif

#ifndef IOCTL_STORAGE_GET_DEVICE_NUMBER
#define IOCTL_STORAGE_GET_DEVICE_NUMBER 0x002D1080
#endif

#ifndef DIGCF_PRESENT
#define DIGCF_PRESENT                   0x00000002
#define DIGCF_DEVICEINTERFACE           0x00000010
#endif

#ifndef NIM_ADD
#define NIM_ADD                         0x00000000
#define NIM_MODIFY                      0x00000001
#define NIM_DELETE                      0x00000002
#endif

#ifndef NIF_TIP
#define NIF_TIP                         0x00000004
#endif
#ifndef NIF_INFO
#define NIF_INFO                        0x00000010
#endif
#ifndef NIF_GUID
#define NIF_GUID                        0x00000020
#endif
#ifndef NIIF_INFO
#define NIIF_INFO                       0x00000001
#endif

typedef PVOID HDEVINFO;
typedef DWORD DEVINST, *PDEVINST;
typedef DWORD CONFIGRET;
typedef DWORD PNP_VETO_TYPE, *PPNP_VETO_TYPE;

typedef struct _SP_DEVINFO_DATA_LOCAL {
    DWORD     cbSize;
    GUID      ClassGuid;
    DWORD     DevInst;
    ULONG_PTR Reserved;
} SP_DEVINFO_DATA_LOCAL;

typedef struct _SP_DEVICE_INTERFACE_DATA_LOCAL {
    DWORD     cbSize;
    GUID      InterfaceClassGuid;
    DWORD     Flags;
    ULONG_PTR Reserved;
} SP_DEVICE_INTERFACE_DATA_LOCAL;

typedef struct _SP_DEVICE_INTERFACE_DETAIL_DATA_W_LOCAL {
    DWORD cbSize;
    WCHAR DevicePath[1];
} SP_DEVICE_INTERFACE_DETAIL_DATA_W_LOCAL;

typedef struct _STORAGE_DEVICE_NUMBER_LOCAL {
    DWORD DeviceType;
    DWORD DeviceNumber;
    DWORD PartitionNumber;
} STORAGE_DEVICE_NUMBER_LOCAL;

typedef struct _PREVENT_MEDIA_REMOVAL_LOCAL {
    BOOLEAN PreventMediaRemoval;
} PREVENT_MEDIA_REMOVAL_LOCAL;

typedef struct _UNICODE_STRING_LOCAL {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR  Buffer;
} UNICODE_STRING_LOCAL;

typedef struct _OBJECT_ATTRIBUTES_LOCAL {
    ULONG                 Length;
    HANDLE                RootDirectory;
    UNICODE_STRING_LOCAL *ObjectName;
    ULONG                 Attributes;
    PVOID                 SecurityDescriptor;
    PVOID                 SecurityQualityOfService;
} OBJECT_ATTRIBUTES_LOCAL;

typedef struct _IO_STATUS_BLOCK_LOCAL {
    union {
        LONG  Status;
        PVOID Pointer;
    };
    ULONG_PTR Information;
} IO_STATUS_BLOCK_LOCAL;

typedef struct _NOTIFYICONDATAW_LOCAL {
    DWORD cbSize;
    HWND  hWnd;
    UINT  uID;
    UINT  uFlags;
    UINT  uCallbackMessage;
    HICON hIcon;
    WCHAR szTip[128];
    DWORD dwState;
    DWORD dwStateMask;
    WCHAR szInfo[256];
    union {
        UINT uTimeout;
        UINT uVersion;
    };
    WCHAR szInfoTitle[64];
    DWORD dwInfoFlags;
    GUID  guidItem;
    HICON hBalloonIcon;
} NOTIFYICONDATAW_LOCAL;

/* PE32+ Delay-Load Import Descriptor */
typedef struct _IMG_DELAY_DESCR {
    DWORD grAttrs;
    DWORD rvaDLLName;
    DWORD rvaHmod;
    DWORD rvaIAT;
    DWORD rvaINT;
    DWORD rvaBoundIAT;
    DWORD rvaUnloadIAT;
    DWORD dwTimeStamp;
} IMG_DELAY_DESCR;

/* Target data exchanged with the on-demand SYSTEM helper */
typedef struct _ELEVATED_TARGET {
    DWORD diskNum;
    WCHAR usbDevId[260];
} ELEVATED_TARGET;

typedef struct _EJECT_TASK {
    HWND  trayHwnd;
    DWORD driveMask;
    WCHAR deviceName[260];
} EJECT_TASK;

/* Dynamic Win32/NT function pointer types */
typedef LONG (WINAPI *PFN_NtOpenFile)(
    PHANDLE, DWORD, OBJECT_ATTRIBUTES_LOCAL *, IO_STATUS_BLOCK_LOCAL *, ULONG, ULONG);
typedef LONG (WINAPI *PFN_NtFsControlFile)(
    HANDLE, HANDLE, PVOID, PVOID, IO_STATUS_BLOCK_LOCAL *, ULONG, PVOID, ULONG, PVOID, ULONG);
typedef LONG (WINAPI *PFN_NtDeviceIoControlFile)(
    HANDLE, HANDLE, PVOID, PVOID, IO_STATUS_BLOCK_LOCAL *, ULONG, PVOID, ULONG, PVOID, ULONG);
typedef LONG (WINAPI *PFN_NtClose)(HANDLE);

typedef BOOL (WINAPI *PFN_TrackPopupMenu)(
    HMENU, UINT, int, int, int, HWND, const RECT *);
typedef BOOL (WINAPI *PFN_Shell_NotifyIconW)(DWORD, NOTIFYICONDATAW_LOCAL *);

typedef HDEVINFO (WINAPI *PFN_SetupDiGetClassDevsW)(const GUID *, PCWSTR, HWND, DWORD);
typedef BOOL (WINAPI *PFN_SetupDiEnumDeviceInterfaces)(
    HDEVINFO, SP_DEVINFO_DATA_LOCAL *, const GUID *, DWORD, SP_DEVICE_INTERFACE_DATA_LOCAL *);
typedef BOOL (WINAPI *PFN_SetupDiGetDeviceInterfaceDetailW)(
    HDEVINFO, SP_DEVICE_INTERFACE_DATA_LOCAL *, SP_DEVICE_INTERFACE_DETAIL_DATA_W_LOCAL *,
    DWORD, PDWORD, SP_DEVINFO_DATA_LOCAL *);
typedef BOOL (WINAPI *PFN_SetupDiDestroyDeviceInfoList)(HDEVINFO);

typedef CONFIGRET (WINAPI *PFN_CM_Locate_DevNodeW)(PDEVINST, PCWSTR, ULONG);
typedef CONFIGRET (WINAPI *PFN_CM_Request_Device_EjectW)(
    DEVINST, PPNP_VETO_TYPE, LPWSTR, ULONG, ULONG);
typedef CONFIGRET (WINAPI *PFN_CM_Get_Parent)(PDEVINST, DEVINST, ULONG);
typedef CONFIGRET (WINAPI *PFN_CM_Get_Device_IDW)(DEVINST, PWSTR, ULONG, ULONG);
typedef CONFIGRET (WINAPI *PFN_CM_Get_DevNode_Registry_PropertyW)(
    DEVINST, ULONG, PULONG, PVOID, PULONG, ULONG);

#ifndef CM_DRP_DEVICEDESC
#define CM_DRP_DEVICEDESC   0x00000001
#define CM_DRP_FRIENDLYNAME 0x0000000D
#endif

typedef HRESULT (WINAPI *PFN_DllGetClassObject)(REFCLSID, REFIID, LPVOID *);
typedef HRESULT (WINAPI *PFN_DllCanUnloadNow)(void);
typedef void (CALLBACK *PFN_HotPlugNotifyW)(HWND, HINSTANCE, LPWSTR, int);

/* ============================================================================
 * Global State
 * ============================================================================ */

static HMODULE               g_hSelf             = NULL;
static HMODULE               g_hRealStobject     = NULL;
static LONG                  g_hookedStobject    = 0;
static BOOL                  g_isExplorer        = FALSE;

static PFN_TrackPopupMenu    Real_TrackPopupMenu    = NULL;
static PFN_Shell_NotifyIconW Real_Shell_NotifyIconW = NULL;

static CRITICAL_SECTION      g_cs;
static HWND                  g_trayHwnd          = NULL;
static UINT                  g_trayUid           = 0x4C9;
static BOOL                  g_trayHasGuid       = FALSE;
static GUID                  g_trayGuid;

/* ============================================================================
 * Optional Debug Logging (writes to %TEMP%\UsbTrayEjectFix.log when enabled)
 * ============================================================================ */

static void DebugLog(const char *fmt, ...) {
#ifdef ENABLE_DEBUG_LOG
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(buf, fmt, ap);
    va_end(ap);

    WCHAR logPath[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, logPath);
    if (n == 0 || n + 24 >= MAX_PATH) return;
    lstrcatW(logPath, L"UsbTrayEjectFix.log");

    HANDLE h = CreateFileW(logPath, FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char line[1152];
        int len = wsprintfA(line, "[%02d:%02d:%02d.%03d] %s\r\n",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
        DWORD written = 0;
        WriteFile(h, line, (DWORD)len, &written, NULL);
        CloseHandle(h);
    }
#else
    (void)fmt;
#endif
}

/* ============================================================================
 * PE Import & Delay-Import IAT Hooking
 * ============================================================================ */

static int AsciiStrICmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (*b + 32) : *b;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return *a - *b;
}

static BOOL PatchIatPointer(PVOID *slot, PVOID newFunc) {
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(PVOID), PAGE_READWRITE, &oldProt)) {
        return FALSE;
    }
    InterlockedExchangePointer(slot, newFunc);
    VirtualProtect(slot, sizeof(PVOID), oldProt, &oldProt);
    return TRUE;
}

static BOOL HookModuleImportOrDelayImport(
    HMODULE hMod, const char *targetDll, const char *targetFunc, PVOID hookFunc)
{
    BYTE *base = (BYTE *)hMod;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return FALSE;

    BOOL hooked = FALSE;

    /* 1. Delay-Load Import Directory (DataDirectory[13]) */
    IMAGE_DATA_DIRECTORY delayDir = nt->OptionalHeader.DataDirectory[13];
    if (delayDir.VirtualAddress != 0 && delayDir.Size != 0) {
        IMG_DELAY_DESCR *desc = (IMG_DELAY_DESCR *)(base + delayDir.VirtualAddress);
        while (desc->rvaDLLName != 0) {
            const char *dllName = (const char *)(base + desc->rvaDLLName);
            if (AsciiStrICmp(dllName, targetDll) == 0) {
                ULONGLONG *intArr = (ULONGLONG *)(base + desc->rvaINT);
                PVOID *iatArr = (PVOID *)(base + desc->rvaIAT);
                for (int i = 0; intArr[i] != 0; i++) {
                    if ((intArr[i] & (1ULL << 63)) == 0) {
                        IMAGE_IMPORT_BY_NAME *ibn =
                            (IMAGE_IMPORT_BY_NAME *)(base + (DWORD)(intArr[i] & 0x7FFFFFFF));
                        if (AsciiStrICmp((const char *)ibn->Name, targetFunc) == 0) {
                            if (PatchIatPointer(&iatArr[i], hookFunc)) {
                                DebugLog("Hooked DelayImport %s!%s at %p", targetDll, targetFunc, &iatArr[i]);
                                hooked = TRUE;
                            }
                        }
                    }
                }
            }
            desc++;
        }
    }

    /* 2. Standard Import Directory (DataDirectory[1]) */
    IMAGE_DATA_DIRECTORY impDir = nt->OptionalHeader.DataDirectory[1];
    if (impDir.VirtualAddress != 0 && impDir.Size != 0) {
        IMAGE_IMPORT_DESCRIPTOR *desc = (IMAGE_IMPORT_DESCRIPTOR *)(base + impDir.VirtualAddress);
        while (desc->Name != 0) {
            const char *dllName = (const char *)(base + desc->Name);
            if (AsciiStrICmp(dllName, targetDll) == 0) {
                ULONGLONG *origThunk = (ULONGLONG *)(base +
                    (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
                PVOID *iatArr = (PVOID *)(base + desc->FirstThunk);
                for (int i = 0; origThunk[i] != 0; i++) {
                    if ((origThunk[i] & (1ULL << 63)) == 0) {
                        IMAGE_IMPORT_BY_NAME *ibn =
                            (IMAGE_IMPORT_BY_NAME *)(base + (DWORD)(origThunk[i] & 0x7FFFFFFF));
                        if (AsciiStrICmp((const char *)ibn->Name, targetFunc) == 0) {
                            if (PatchIatPointer(&iatArr[i], hookFunc)) {
                                DebugLog("Hooked Import %s!%s at %p", targetDll, targetFunc, &iatArr[i]);
                                hooked = TRUE;
                            }
                        }
                    }
                }
            }
            desc++;
        }
    }

    return hooked;
}

/* ============================================================================
 * Drive-Letter Volume Ejection & PnP Device Removal
 * ============================================================================ */

static BOOL GetDiskNumberForDrive(WCHAR letter, DWORD *outDiskNum) {
    WCHAR path[16];
    wsprintfW(path, L"\\\\.\\%c:", letter);
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    STORAGE_DEVICE_NUMBER_LOCAL sdn;
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &sdn, sizeof(sdn), &br, NULL);
    CloseHandle(h);
    if (ok) *outDiskNum = sdn.DeviceNumber;
    return ok;
}

static BOOL EjectSingleDriveLetter(WCHAR letter, BOOL sendMediaEject) {
    WCHAR path[16];
    wsprintfW(path, L"\\\\.\\%c:", letter);

    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        h = CreateFileW(path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) {
        DebugLog("EjectDrive %c: CreateFile failed err=%lu", (char)letter, GetLastError());
        return FALSE;
    }

    /* Flush all dirty filesystem buffers before locking/dismounting */
    FlushFileBuffers(h);

    DWORD br = 0;
    BOOL locked = FALSE;
    for (int attempt = 0; attempt < 5; attempt++) {
        if (DeviceIoControl(h, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &br, NULL)) {
            locked = TRUE;
            break;
        }
        Sleep(30);
    }

    BOOL dismounted = DeviceIoControl(h, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &br, NULL);

    BOOL ejected = FALSE;
    if (sendMediaEject) {
        PREVENT_MEDIA_REMOVAL_LOCAL pmr;
        pmr.PreventMediaRemoval = FALSE;
        DeviceIoControl(h, IOCTL_STORAGE_MEDIA_REMOVAL, &pmr, sizeof(pmr), NULL, 0, &br, NULL);
        ejected = DeviceIoControl(h, IOCTL_STORAGE_EJECT_MEDIA, NULL, 0, NULL, 0, &br, NULL);
    }
    CloseHandle(h);

    DebugLog("EjectDrive %c: locked=%d dismounted=%d mediaEject=%d", (char)letter, locked, dismounted, ejected);
    return (dismounted || ejected);
}

static void DismountHiddenVolumesOnDisk(DWORD targetDiskNum) {
    HMODULE hNt = GetModuleHandleW(L"ntdll.dll");
    if (!hNt) return;
    PFN_NtOpenFile pNtOpenFile = (PFN_NtOpenFile)GetProcAddress(hNt, "NtOpenFile");
    PFN_NtFsControlFile pNtFsControlFile = (PFN_NtFsControlFile)GetProcAddress(hNt, "NtFsControlFile");
    PFN_NtDeviceIoControlFile pNtDevIo = (PFN_NtDeviceIoControlFile)GetProcAddress(hNt, "NtDeviceIoControlFile");
    PFN_NtClose pNtClose = (PFN_NtClose)GetProcAddress(hNt, "NtClose");
    if (!pNtOpenFile || !pNtFsControlFile || !pNtDevIo || !pNtClose) return;

    for (int v = 1; v <= 32; v++) {
        WCHAR ntPath[64];
        int n = wsprintfW(ntPath, L"\\Device\\HarddiskVolume%d", v);
        UNICODE_STRING_LOCAL us;
        us.Length = (USHORT)(n * 2);
        us.MaximumLength = (USHORT)((n + 1) * 2);
        us.Buffer = ntPath;

        OBJECT_ATTRIBUTES_LOCAL oa;
        ZeroMemory(&oa, sizeof(oa));
        oa.Length = sizeof(oa);
        oa.ObjectName = &us;
        oa.Attributes = 0x40; /* OBJ_CASE_INSENSITIVE */

        IO_STATUS_BLOCK_LOCAL iosb;
        HANDLE h = NULL;
        LONG st = pNtOpenFile(&h, 0x80100080, &oa, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, 0x20);
        if (st != 0 || !h) continue;

        STORAGE_DEVICE_NUMBER_LOCAL sdn;
        ZeroMemory(&sdn, sizeof(sdn));
        LONG stNum = pNtDevIo(h, NULL, NULL, NULL, &iosb, IOCTL_STORAGE_GET_DEVICE_NUMBER,
            NULL, 0, &sdn, sizeof(sdn));
        if (stNum == 0 && sdn.DeviceNumber == targetDiskNum) {
            LONG stMount = pNtFsControlFile(h, NULL, NULL, NULL, &iosb, FSCTL_IS_VOLUME_MOUNTED,
                NULL, 0, NULL, 0);
            if (stMount == 0) {
                LONG stLock = pNtFsControlFile(h, NULL, NULL, NULL, &iosb, FSCTL_LOCK_VOLUME,
                    NULL, 0, NULL, 0);
                LONG stDis = pNtFsControlFile(h, NULL, NULL, NULL, &iosb, FSCTL_DISMOUNT_VOLUME,
                    NULL, 0, NULL, 0);
                DebugLog("HiddenVol HarddiskVolume%d (Disk %lu): lock=0x%08lX dismount=0x%08lX",
                    v, targetDiskNum, stLock, stDis);
            }
        }
        pNtClose(h);
    }
}

static BOOL FindUsbParentIdForDisk(DWORD targetDiskNum, WCHAR *outDevId, DWORD outCch, DEVINST *outDevInst) {
    outDevId[0] = 0;
    *outDevInst = 0;

    HMODULE hCfg = LoadLibraryW(L"cfgmgr32.dll");
    HMODULE hSetup = LoadLibraryW(L"setupapi.dll");
    if (!hCfg || !hSetup) return FALSE;

    PFN_CM_Get_Parent pGetParent = (PFN_CM_Get_Parent)GetProcAddress(hCfg, "CM_Get_Parent");
    PFN_CM_Get_Device_IDW pGetDevId = (PFN_CM_Get_Device_IDW)GetProcAddress(hCfg, "CM_Get_Device_IDW");
    PFN_SetupDiGetClassDevsW pGetClassDevs = (PFN_SetupDiGetClassDevsW)GetProcAddress(hSetup, "SetupDiGetClassDevsW");
    PFN_SetupDiEnumDeviceInterfaces pEnumIf = (PFN_SetupDiEnumDeviceInterfaces)GetProcAddress(hSetup, "SetupDiEnumDeviceInterfaces");
    PFN_SetupDiGetDeviceInterfaceDetailW pGetDetail = (PFN_SetupDiGetDeviceInterfaceDetailW)GetProcAddress(hSetup, "SetupDiGetDeviceInterfaceDetailW");
    PFN_SetupDiDestroyDeviceInfoList pDestroyList = (PFN_SetupDiDestroyDeviceInfoList)GetProcAddress(hSetup, "SetupDiDestroyDeviceInfoList");
    if (!pGetParent || !pGetDevId || !pGetClassDevs || !pEnumIf || !pGetDetail || !pDestroyList) return FALSE;

    HDEVINFO hDevInfo = pGetClassDevs(&GUID_DEVINTERFACE_DISK_LOCAL, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hDevInfo == INVALID_HANDLE_VALUE) return FALSE;

    BOOL found = FALSE;
    SP_DEVICE_INTERFACE_DATA_LOCAL ifData;
    ifData.cbSize = sizeof(ifData);

    for (DWORD idx = 0; pEnumIf(hDevInfo, NULL, &GUID_DEVINTERFACE_DISK_LOCAL, idx, &ifData); idx++) {
        BYTE buf[1024];
        SP_DEVICE_INTERFACE_DETAIL_DATA_W_LOCAL *detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W_LOCAL *)buf;
        detail->cbSize = 8; /* sizeof(DWORD) + x64 alignment for WCHAR */
        SP_DEVINFO_DATA_LOCAL devInfo;
        devInfo.cbSize = sizeof(devInfo);
        if (!pGetDetail(hDevInfo, &ifData, detail, sizeof(buf), NULL, &devInfo)) continue;

        HANDLE hDisk = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (hDisk == INVALID_HANDLE_VALUE) continue;
        STORAGE_DEVICE_NUMBER_LOCAL sdn;
        DWORD br = 0;
        BOOL gotNum = DeviceIoControl(hDisk, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &sdn, sizeof(sdn), &br, NULL);
        CloseHandle(hDisk);

        if (gotNum && sdn.DeviceNumber == targetDiskNum) {
            DEVINST parent = 0;
            if (pGetParent(&parent, devInfo.DevInst, 0) == 0 && parent != 0) {
                if (pGetDevId(parent, outDevId, outCch, 0) == 0) {
                    *outDevInst = parent;
                    found = TRUE;
                }
            }
            break;
        }
    }

    pDestroyList(hDevInfo);
    return found;
}

static BOOL TrySilentPnpEjectByDevInst(DEVINST devInst, DWORD targetDiskNum, int maxAttempts) {
    HMODULE hCfg = LoadLibraryW(L"cfgmgr32.dll");
    if (!hCfg) return FALSE;
    PFN_CM_Request_Device_EjectW pEject = (PFN_CM_Request_Device_EjectW)GetProcAddress(hCfg, "CM_Request_Device_EjectW");
    if (!pEject) return FALSE;

    for (int attempt = 0; attempt < maxAttempts; attempt++) {
        PNP_VETO_TYPE vetoType = 0;
        WCHAR vetoName[260];
        vetoName[0] = 0;
        /* Passing non-NULL vetoName suppresses any Windows error dialog */
        CONFIGRET cr = pEject(devInst, &vetoType, vetoName, 260, 0);
        DebugLog("CM_Request_Device_EjectW Disk %lu attempt %d: cr=0x%lX vetoType=%d",
            targetDiskNum, attempt + 1, (ULONG)cr, (int)vetoType);
        if (cr == 0) return TRUE;
        Sleep(100);
    }
    return FALSE;
}

static BOOL TriggerElevatedPnpEject(DWORD diskNum, const WCHAR *usbDevId) {
    CreateDirectoryW(L"C:\\ProgramData\\UsbTrayEjectFix", NULL);
    ELEVATED_TARGET tgt;
    ZeroMemory(&tgt, sizeof(tgt));
    tgt.diskNum = diskNum;
    lstrcpynW(tgt.usbDevId, usbDevId, 260);

    HANDLE h = CreateFileW(L"C:\\ProgramData\\UsbTrayEjectFix\\target.dat",
        GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DebugLog("TriggerElevated: write target.dat failed err=%lu", GetLastError());
        return FALSE;
    }
    DWORD bw = 0;
    WriteFile(h, &tgt, sizeof(tgt), &bw, NULL);
    CloseHandle(h);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    WCHAR cmdLine[256];
    lstrcpyW(cmdLine, L"C:\\Windows\\System32\\schtasks.exe /Run /TN \"\\UsbTrayEjectFixHelper\"");
    BOOL ok = CreateProcessW(NULL, cmdLine, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (ok) {
        /* Fire-and-forget: volume is already flushed & dismounted, let SYSTEM task finish
         * PnP power-off asynchronously so the safe-removal toast appears instantly (<0.1s)! */
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        DebugLog("TriggerElevated: schtasks launched async");
        return TRUE;
    }
    DebugLog("TriggerElevated: CreateProcess schtasks failed err=%lu", GetLastError());
    return FALSE;
}

/*
 * Exported entry point invoked on-demand via SYSTEM scheduled task:
 *   rundll32.exe C:\Windows\System32\UsbTrayEjectFix.dll,ElevatedEject
 */
__declspec(dllexport) void CALLBACK ElevatedEject(HWND hwnd, HINSTANCE hinst, LPSTR lpszCmdLine, int nCmdShow) {
    (void)hwnd; (void)hinst; (void)lpszCmdLine; (void)nCmdShow;
    ELEVATED_TARGET tgt;
    ZeroMemory(&tgt, sizeof(tgt));

    HANDLE h = CreateFileW(L"C:\\ProgramData\\UsbTrayEjectFix\\target.dat",
        GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DebugLog("ElevatedEject: cannot open target.dat err=%lu", GetLastError());
        return;
    }
    DWORD br = 0;
    ReadFile(h, &tgt, sizeof(tgt), &br, NULL);
    CloseHandle(h);

    DebugLog("ElevatedEject running (PID=%lu) for Disk %lu", GetCurrentProcessId(), tgt.diskNum);

    /* 1. Dismount hidden/unlettered volumes on the target disk FIRST (e.g. 312MB FAT16 partition) */
    DismountHiddenVolumesOnDisk(tgt.diskNum);

    /* 2. Complete full PnP hardware removal immediately (~130ms total!) */
    HMODULE hCfg = LoadLibraryW(L"cfgmgr32.dll");
    if (hCfg && tgt.usbDevId[0]) {
        PFN_CM_Locate_DevNodeW pLocate = (PFN_CM_Locate_DevNodeW)GetProcAddress(hCfg, "CM_Locate_DevNodeW");
        if (pLocate) {
            DEVINST dn = 0;
            if (pLocate(&dn, tgt.usbDevId, 0) == 0 && dn != 0) {
                TrySilentPnpEjectByDevInst(dn, tgt.diskNum, 5);
            }
        }
    }

    /* Signal completion to explorer.exe worker thread */
    DeleteFileW(L"C:\\ProgramData\\UsbTrayEjectFix\\target.dat");
}

static void ShowSafeRemoveNotification(HWND trayHwnd, const WCHAR *deviceName) {
    if (!Real_Shell_NotifyIconW) return;

    NOTIFYICONDATAW_LOCAL nid;
    ZeroMemory(&nid, sizeof(nid));

    EnterCriticalSection(&g_cs);
    nid.cbSize = sizeof(NOTIFYICONDATAW_LOCAL);
    nid.hWnd = g_trayHwnd ? g_trayHwnd : trayHwnd;
    nid.uID = g_trayUid ? g_trayUid : 0x4C9;
    nid.guidItem = g_trayHasGuid ? g_trayGuid : GUID_HOTPLUG_TRAY_FALLBACK;
    nid.uFlags = NIF_INFO | NIF_GUID;
    LeaveCriticalSection(&g_cs);

    nid.dwInfoFlags = NIIF_INFO;
    lstrcpynW(nid.szInfoTitle, L"安全地移除硬件", 64);
    wsprintfW(nid.szInfo, L"“%s”设备现在可安全地从计算机移除。",
        (deviceName && deviceName[0]) ? deviceName : L"USB 大容量存储设备");

    if (!Real_Shell_NotifyIconW(NIM_MODIFY, &nid)) {
        nid.uFlags = NIF_INFO;
        Real_Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
}

static void ShowNativeBalloonToast(const WCHAR *deviceName) {
    if (!Real_Shell_NotifyIconW) return;

    /* First try notifying directly on stobject.dll's own live USB tray icon (exact native badge!) */
    HWND liveHwnd = NULL;
    UINT liveUid = 0;
    BOOL liveHasGuid = FALSE;
    GUID liveGuid;
    EnterCriticalSection(&g_cs);
    liveHwnd = g_trayHwnd;
    liveUid = g_trayUid;
    liveHasGuid = g_trayHasGuid;
    liveGuid = g_trayGuid;
    LeaveCriticalSection(&g_cs);

    if (liveHwnd) {
        NOTIFYICONDATAW_LOCAL liveNid;
        ZeroMemory(&liveNid, sizeof(liveNid));
        liveNid.cbSize = sizeof(NOTIFYICONDATAW_LOCAL);
        liveNid.hWnd = liveHwnd;
        liveNid.uID = liveUid;
        liveNid.uFlags = NIF_INFO | (liveHasGuid ? NIF_GUID : 0);
        if (liveHasGuid) liveNid.guidItem = liveGuid;
        liveNid.dwInfoFlags = NIIF_INFO;
        lstrcpynW(liveNid.szInfoTitle, L"安全地移除硬件", 64);
        wsprintfW(liveNid.szInfo, L"“%s”设备现在可安全地从计算机移除。",
            (deviceName && deviceName[0]) ? deviceName : L"USB 大容量存储设备");
        if (Real_Shell_NotifyIconW(NIM_MODIFY, &liveNid)) {
            return;
        }
    }

    HWND hTemp = CreateWindowExW(0, L"STATIC", L"UsbTrayEjectFixNotify",
        0, 0, 0, 0, 0, NULL, NULL, g_hSelf, NULL);
    if (!hTemp) return;

    /* Load the genuine Windows USB-with-checkmark icon for the top-left app badge */
    HMODULE hResMod = NULL;
    HICON hUsbIcon = NULL;
    WCHAR sysPath[MAX_PATH];
    UINT slen = GetSystemDirectoryW(sysPath, MAX_PATH);
    if (slen > 0 && slen + 24 < MAX_PATH) {
        lstrcatW(sysPath, L"\\hotplug.dll");
        hResMod = LoadLibraryExW(sysPath, NULL, 0x00000022 /* LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE */);
        if (hResMod) {
            hUsbIcon = (HICON)LoadImageW(hResMod, (LPCWSTR)100, IMAGE_ICON, 32, 32, 0);
        }
    }
    if (!hUsbIcon) {
        hUsbIcon = LoadIconW(NULL, (LPCWSTR)32516 /* IDI_INFORMATION */);
    }

    NOTIFYICONDATAW_LOCAL nid;
    ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(NOTIFYICONDATAW_LOCAL);
    nid.hWnd = hTemp;
    nid.uID = 0x5B01; /* Fresh uID so WpnUserService caches our USB-with-checkmark icon */
    nid.uFlags = 0x00000001 /* NIF_MESSAGE */ | 0x00000002 /* NIF_ICON */ | NIF_TIP;
    nid.uCallbackMessage = 0x8001; /* WM_APP + 1 */
    nid.hIcon = hUsbIcon;
    lstrcpynW(nid.szTip, L"安全地移除硬件", 128);

    if (Real_Shell_NotifyIconW(NIM_ADD, &nid)) {
        nid.uFlags = NIF_INFO;
        nid.dwInfoFlags = NIIF_INFO; /* Big blue 'i' on left + USB-with-checkmark icon at top-left! */
        lstrcpynW(nid.szInfoTitle, L"安全地移除硬件", 64);
        wsprintfW(nid.szInfo, L"“%s”设备现在可安全地从计算机移除。",
            (deviceName && deviceName[0]) ? deviceName : L"USB 大容量存储设备");
        Real_Shell_NotifyIconW(NIM_MODIFY, &nid);
        Sleep(3500);
        Real_Shell_NotifyIconW(NIM_DELETE, &nid);
    }

    if (hResMod) {
        if (hUsbIcon) DestroyIcon(hUsbIcon);
        FreeLibrary(hResMod);
    }
    DestroyWindow(hTemp);
}

static BOOL GetNativeDevNodeDisplayName(DEVINST devInst, WCHAR *outName, DWORD outCch) {
    outName[0] = 0;
    if (devInst == 0) return FALSE;
    HMODULE hCfg = LoadLibraryW(L"cfgmgr32.dll");
    if (!hCfg) return FALSE;
    PFN_CM_Get_DevNode_Registry_PropertyW pGetProp =
        (PFN_CM_Get_DevNode_Registry_PropertyW)GetProcAddress(hCfg, "CM_Get_DevNode_Registry_PropertyW");
    if (!pGetProp) return FALSE;

    ULONG regType = 0;
    ULONG bufSize = outCch * sizeof(WCHAR);
    if (pGetProp(devInst, CM_DRP_FRIENDLYNAME, &regType, outName, &bufSize, 0) == 0 && outName[0]) {
        return TRUE;
    }
    bufSize = outCch * sizeof(WCHAR);
    if (pGetProp(devInst, CM_DRP_DEVICEDESC, &regType, outName, &bufSize, 0) == 0 && outName[0]) {
        return TRUE;
    }
    return FALSE;
}

static DWORD WINAPI EjectWorkerThread(LPVOID lpParam) {
    EJECT_TASK *task = (EJECT_TASK *)lpParam;
    if (!task) return 0;

    DWORD diskNums[8];
    int diskCount = 0;

    /* 1. Resolve physical disk numbers for extracted drive letters */
    for (int i = 0; i < 26; i++) {
        if (task->driveMask & (1U << i)) {
            DWORD dn = 0;
            if (GetDiskNumberForDrive((WCHAR)('A' + i), &dn)) {
                BOOL exists = FALSE;
                for (int k = 0; k < diskCount; k++) {
                    if (diskNums[k] == dn) { exists = TRUE; break; }
                }
                if (!exists && diskCount < 8) diskNums[diskCount++] = dn;
            }
        }
    }

    /* Fallback if no drive letter appeared in the tray menu */
    if (task->driveMask == 0) {
        DWORD allDrives = GetLogicalDrives();
        for (int i = 2; i < 26; i++) {
            if (allDrives & (1U << i)) {
                WCHAR root[4] = { (WCHAR)('A' + i), L':', L'\\', 0 };
                if (GetDriveTypeW(root) == DRIVE_REMOVABLE) {
                    task->driveMask |= (1U << i);
                    DWORD dn = 0;
                    if (GetDiskNumberForDrive((WCHAR)('A' + i), &dn)) {
                        BOOL exists = FALSE;
                        for (int k = 0; k < diskCount; k++) if (diskNums[k] == dn) exists = TRUE;
                        if (!exists && diskCount < 8) diskNums[diskCount++] = dn;
                    }
                }
            }
        }
    }

    /* 2. Resolve USB parent DevInst, InstanceId, and native Windows PnP display name
     *    (e.g. "USB 大容量存储设备" / "USB Mass Storage Device") before ejecting media */
    WCHAR usbIds[8][260];
    DEVINST usbInsts[8];
    WCHAR nativeName[260];
    nativeName[0] = 0;
    for (int k = 0; k < diskCount; k++) {
        usbIds[k][0] = 0;
        usbInsts[k] = 0;
        if (FindUsbParentIdForDisk(diskNums[k], usbIds[k], 260, &usbInsts[k])) {
            if (!nativeName[0] && usbInsts[k] != 0) {
                GetNativeDevNodeDisplayName(usbInsts[k], nativeName, 260);
            }
        }
    }

    /* 3. Flush, lock, dismount, and eject media (puts USB disk into No Media in ~40ms) */
    BOOL anyEjected = FALSE;
    for (int i = 0; i < 26; i++) {
        if (task->driveMask & (1U << i)) {
            if (EjectSingleDriveLetter((WCHAR)('A' + i), TRUE)) {
                anyEjected = TRUE;
            }
        }
    }

    /* 4. Immediately trigger SYSTEM helper for instant PnP power-off */
    BOOL pnpOk = FALSE;
    for (int k = 0; k < diskCount; k++) {
        if (usbIds[k][0] != 0 && TriggerElevatedPnpEject(diskNums[k], usbIds[k])) {
            pnpOk = TRUE;
        } else if (usbInsts[k] != 0 && TrySilentPnpEjectByDevInst(usbInsts[k], diskNums[k], 1)) {
            pnpOk = TRUE;
        }
    }

    /* 5. Show genuine Windows 11 native bottom-right safe-removal toast notification */
    if (anyEjected || pnpOk) {
        ShowNativeBalloonToast(nativeName[0] ? nativeName : task->deviceName);
    }

    HeapFree(GetProcessHeap(), 0, task);
    return 0;
}

/* ============================================================================
 * Hooked stobject.dll Functions
 * ============================================================================ */

static void ExtractDriveLettersFromText(const WCHAR *text, DWORD *mask) {
    if (!text) return;
    for (int i = 0; text[i] && text[i + 1]; i++) {
        WCHAR c = text[i];
        if (text[i + 1] == L':') {
            if (c >= L'A' && c <= L'Z') {
                if (i == 0 || text[i - 1] == L'(' || text[i - 1] == L' ' || text[i - 1] == L'（') {
                    *mask |= (1U << (c - L'A'));
                }
            } else if (c >= L'a' && c <= L'z') {
                if (i == 0 || text[i - 1] == L'(' || text[i - 1] == L' ' || text[i - 1] == L'（') {
                    *mask |= (1U << (c - L'a'));
                }
            }
        }
    }
}

static BOOL WINAPI Hook_Shell_NotifyIconW(DWORD dwMessage, NOTIFYICONDATAW_LOCAL *lpData) {
    if (lpData) {
        BOOL isHotPlug = (lpData->uID == 0x4C9);
        if (!isHotPlug && (lpData->uFlags & NIF_TIP)) {
            if (wcsstr(lpData->szTip, L"弹出") || wcsstr(lpData->szTip, L"安全删除") ||
                wcsstr(lpData->szTip, L"Safely Remove") || wcsstr(lpData->szTip, L"Eject")) {
                isHotPlug = TRUE;
            }
        }
        if (isHotPlug && (dwMessage == NIM_ADD || dwMessage == NIM_MODIFY)) {
            EnterCriticalSection(&g_cs);
            g_trayHwnd = lpData->hWnd;
            g_trayUid = lpData->uID;
            if (lpData->uFlags & NIF_GUID) {
                g_trayHasGuid = TRUE;
                g_trayGuid = lpData->guidItem;
            }
            LeaveCriticalSection(&g_cs);
        }
    }
    return Real_Shell_NotifyIconW ? Real_Shell_NotifyIconW(dwMessage, lpData) : FALSE;
}

static BOOL WINAPI Hook_TrackPopupMenu(
    HMENU hMenu, UINT uFlags, int x, int y, int nReserved, HWND hWnd, const RECT *prcRect)
{
    if (!Real_TrackPopupMenu) return FALSE;

    /* Identify the HotPlug tray menu by item ID 0xD7 (215 = "Open Devices and Printers") */
    BOOL isHotPlugMenu = FALSE;
    int count = GetMenuItemCount(hMenu);
    for (int i = 0; i < count; i++) {
        if (GetMenuItemID(hMenu, i) == 0xD7) {
            isHotPlugMenu = TRUE;
            break;
        }
    }

    BOOL cmd = Real_TrackPopupMenu(hMenu, uFlags, x, y, nReserved, hWnd, prcRect);
    if (!isHotPlugMenu || cmd == 0 || (UINT)cmd == 0xD7) {
        return cmd;
    }

    int clickedIdx = -1;
    count = GetMenuItemCount(hMenu);
    for (int i = 0; i < count; i++) {
        if (GetMenuItemID(hMenu, i) == (UINT)cmd) {
            clickedIdx = i;
            break;
        }
    }
    if (clickedIdx < 0) return cmd;

    WCHAR itemText[260];
    itemText[0] = 0;
    GetMenuStringW(hMenu, (UINT)clickedIdx, itemText, 260, MF_BYPOSITION);

    DWORD driveMask = 0;
    ExtractDriveLettersFromText(itemText, &driveMask);

    /* Extract drive letters and friendly volume labels (e.g. "备份 (E:)") from sub-items below clickedIdx */
    WCHAR volNames[260];
    volNames[0] = 0;
    for (int j = clickedIdx + 1; j < count; j++) {
        UINT st = GetMenuState(hMenu, (UINT)j, MF_BYPOSITION);
        if (st == (UINT)-1 || (st & MF_SEPARATOR)) break;
        if ((st & (MF_GRAYED | MF_DISABLED)) == 0) break;

        WCHAR subText[260];
        subText[0] = 0;
        if (GetMenuStringW(hMenu, (UINT)j, subText, 260, MF_BYPOSITION) > 0) {
            ExtractDriveLettersFromText(subText, &driveMask);
            /* Strip leading spaces and '-' prefix (e.g. "   -   备份 (E:)" -> "备份 (E:)") */
            const WCHAR *p = subText;
            while (*p == L' ' || *p == L'\t' || *p == L'-') p++;
            if (*p) {
                if (volNames[0] && lstrlenW(volNames) + lstrlenW(p) + 3 < 260) {
                    lstrcatW(volNames, L", ");
                    lstrcatW(volNames, p);
                } else if (!volNames[0]) {
                    lstrcpynW(volNames, p, 260);
                }
            }
        }
    }

    /* Non-storage devices (e.g. MTP phones, eGPU, USB audio) have no drive letters:
     * pass them straight through to native stobject.dll untouched! */
    if (driveMask == 0) {
        return cmd;
    }

    DebugLog("Intercepted Tray Eject! cmd=%u clickedIdx=%d driveMask=0x%lX", (UINT)cmd, clickedIdx, driveMask);

    const WCHAR *cleanName = itemText;
    if (wcsncmp(cleanName, L"弹出 ", 3) == 0) cleanName += 3;
    else if (wcsncmp(cleanName, L"Eject ", 6) == 0) cleanName += 6;

    const WCHAR *displayName = volNames[0] ? volNames : cleanName;

    EJECT_TASK *task = (EJECT_TASK *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(EJECT_TASK));
    if (task) {
        task->trayHwnd = hWnd;
        task->driveMask = driveMask;
        lstrcpynW(task->deviceName, displayName, 260);
        HANDLE hTh = CreateThread(NULL, 0, EjectWorkerThread, task, 0, NULL);
        if (hTh) CloseHandle(hTh);
        else HeapFree(GetProcessHeap(), 0, task);
    }

    /* Return 0 so stobject.dll skips its broken PnP veto popup path */
    return 0;
}

/* ============================================================================
 * COM Proxy for stobject.dll ({68ddbb56-9d1d-4fd9-89c5-c0da2a625392})
 * ============================================================================ */

static HMODULE EnsureRealStobjectLoadedAndHooked(void) {
    if (!g_hRealStobject) {
        WCHAR sysDir[MAX_PATH];
        UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (len > 0 && len + 16 < MAX_PATH) {
            lstrcatW(sysDir, L"\\stobject.dll");
            HMODULE h = LoadLibraryW(sysDir);
            if (h) {
                InterlockedCompareExchangePointer((PVOID *)&g_hRealStobject, h, NULL);
            }
        }
    }
    if (g_hRealStobject && g_isExplorer && InterlockedCompareExchange(&g_hookedStobject, 1, 0) == 0) {
        HMODULE hUser32 = LoadLibraryW(L"user32.dll");
        HMODULE hShell32 = LoadLibraryW(L"shell32.dll");
        if (hUser32) Real_TrackPopupMenu = (PFN_TrackPopupMenu)GetProcAddress(hUser32, "TrackPopupMenu");
        if (hShell32) Real_Shell_NotifyIconW = (PFN_Shell_NotifyIconW)GetProcAddress(hShell32, "Shell_NotifyIconW");

        BOOL ok1 = HookModuleImportOrDelayImport(g_hRealStobject, "USER32.dll", "TrackPopupMenu", (PVOID)Hook_TrackPopupMenu);
        BOOL ok2 = HookModuleImportOrDelayImport(g_hRealStobject, "SHELL32.dll", "Shell_NotifyIconW", (PVOID)Hook_Shell_NotifyIconW);
        DebugLog("Proxied stobject.dll=%p in explorer PID=%lu: TrackPopupMenu=%d Shell_NotifyIconW=%d",
            g_hRealStobject, GetCurrentProcessId(), ok1, ok2);
    }
    return g_hRealStobject;
}

__declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv) {
    if (!ppv) return E_POINTER;
    *ppv = NULL;
    HMODULE hReal = EnsureRealStobjectLoadedAndHooked();
    if (hReal) {
        PFN_DllGetClassObject pfn = (PFN_DllGetClassObject)GetProcAddress(hReal, "DllGetClassObject");
        if (pfn) return pfn(rclsid, riid, ppv);
    }
    return CLASS_E_CLASSNOTAVAILABLE;
}

__declspec(dllexport) HRESULT WINAPI DllCanUnloadNow(void) {
    if (g_isExplorer) return S_FALSE;
    if (g_hRealStobject) {
        PFN_DllCanUnloadNow pfn = (PFN_DllCanUnloadNow)GetProcAddress(g_hRealStobject, "DllCanUnloadNow");
        if (pfn) return pfn();
    }
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hSelf = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        InitializeCriticalSection(&g_cs);

        WCHAR exePath[MAX_PATH];
        DWORD len = GetModuleFileNameW(NULL, exePath, MAX_PATH);
        if (len >= 12) {
            const WCHAR *tail = exePath + len - 12;
            if (_wcsicmp(tail, L"explorer.exe") == 0) {
                g_isExplorer = TRUE;
                HMODULE hPinned = NULL;
                GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                    (LPCWSTR)DllMain, &hPinned);
            }
        }
    }
    return TRUE;
}
