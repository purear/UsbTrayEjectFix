@echo off
setlocal
chcp 65001 >nul

net session >nul 2>&1
if %errorlevel% neq 0 (
    echo [Error] Please right-click uninstall.bat and select "Run as administrator".
    pause
    exit /b 1
)

set "DST=C:\Windows\System32\UsbTrayEjectFix.dll"
set "CLSID={68ddbb56-9d1d-4fd9-89c5-c0da2a625392}"

echo [1/4] Removing HKCU COM proxy...
reg delete "HKCU\Software\Classes\CLSID\%CLSID%" /f >nul 2>&1

echo [2/4] Removing on-demand SYSTEM helper task...
schtasks /Delete /TN "\UsbTrayEjectFixHelper" /F >nul 2>&1
rmdir /s /q "C:\ProgramData\UsbTrayEjectFix" >nul 2>&1

echo [3/4] Restarting Windows Explorer to unload DLL...
taskkill /f /im explorer.exe >nul 2>&1
timeout /t 2 /nobreak >nul
start explorer.exe
timeout /t 2 /nobreak >nul

echo [4/4] Removing DLL from System32...
if exist "%DST%" del /f /q "%DST%" >nul 2>&1
if exist "%DST%.old" del /f /q "%DST%.old" >nul 2>&1

echo.
echo [Done] UsbTrayEjectFix has been completely uninstalled.
pause
endlocal
