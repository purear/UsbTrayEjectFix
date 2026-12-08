@echo off
setlocal
chcp 65001 >nul

net session >nul 2>&1
if %errorlevel% neq 0 (
    echo [Error] Please right-click install.bat and select "Run as administrator".
    pause
    exit /b 1
)

cd /d "%~dp0\.."
set "SRC=%CD%\dist\UsbTrayEjectFix.dll"
set "DST=C:\Windows\System32\UsbTrayEjectFix.dll"
set "OLD=C:\Windows\System32\UsbTrayEjectFix.dll.old"
set "CLSID={68ddbb56-9d1d-4fd9-89c5-c0da2a625392}"

if not exist "%SRC%" (
    echo [Error] dist\UsbTrayEjectFix.dll not found. Run scripts\build.bat first.
    pause
    exit /b 1
)

echo [1/4] Installing UsbTrayEjectFix.dll to System32...
if exist "%OLD%" del /f /q "%OLD%" >nul 2>&1
if exist "%DST%" move /y "%DST%" "%OLD%" >nul 2>&1
copy /y "%SRC%" "%DST%" >nul
if %errorlevel% neq 0 (
    echo [Error] Failed to copy DLL to %DST%.
    pause
    exit /b 1
)

echo [2/4] Registering HKCU COM proxy for stobject.dll...
reg add "HKCU\Software\Classes\CLSID\%CLSID%\InProcServer32" /ve /t REG_SZ /d "%DST%" /f >nul
reg add "HKCU\Software\Classes\CLSID\%CLSID%\InProcServer32" /v "ThreadingModel" /t REG_SZ /d "Apartment" /f >nul

echo [3/4] Registering on-demand SYSTEM helper task ^(zero background process^)...
if not exist "C:\ProgramData\UsbTrayEjectFix" mkdir "C:\ProgramData\UsbTrayEjectFix"
icacls "C:\ProgramData\UsbTrayEjectFix" /grant "*S-1-5-11:(OI)(CI)M" /Q >nul

powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$action = New-ScheduledTaskAction -Execute 'C:\Windows\System32\rundll32.exe' -Argument 'C:\Windows\System32\UsbTrayEjectFix.dll,ElevatedEject';" ^
  "$principal = New-ScheduledTaskPrincipal -UserId 'NT AUTHORITY\SYSTEM' -LogonType ServiceAccount -RunLevel Highest;" ^
  "$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -MultipleInstances Parallel -ExecutionTimeLimit (New-TimeSpan -Minutes 1);" ^
  "Register-ScheduledTask -TaskName 'UsbTrayEjectFixHelper' -Action $action -Principal $principal -Settings $settings -Force | Out-Null;" ^
  "$svc = New-Object -ComObject Schedule.Service; $svc.Connect();" ^
  "$task = $svc.GetFolder('\').GetTask('UsbTrayEjectFixHelper');" ^
  "$sd = $task.GetSecurityDescriptor(0xF);" ^
  "if ($sd -notmatch '\(A;;GRGX;;;AU\)') { $task.SetSecurityDescriptor($sd + '(A;;GRGX;;;AU)', 0) }"

echo [4/4] Restarting Windows Explorer...
taskkill /f /im explorer.exe >nul 2>&1
timeout /t 2 /nobreak >nul
start explorer.exe
timeout /t 2 /nobreak >nul
if exist "%OLD%" del /f /q "%OLD%" >nul 2>&1

echo.
echo [Done] UsbTrayEjectFix installed successfully!
echo You can now right-click the native System Tray USB icon to eject cleanly.
pause
endlocal
