@echo off
setlocal
cd /d "%~dp0\.."

if not exist "dist" mkdir "dist"

set "EXTRA_FLAGS="
if /i "%1"=="debug" set "EXTRA_FLAGS=-DENABLE_DEBUG_LOG"

where tcc.exe >nul 2>&1
if %errorlevel%==0 (
    echo [Build] Using TinyCC ^(tcc.exe^)...
    tcc.exe -shared %EXTRA_FLAGS% -o "dist\UsbTrayEjectFix.dll" "src\UsbTrayEjectFix.c" -luser32 -lkernel32
    del /q "dist\UsbTrayEjectFix.def" 2>nul
    goto :done
)

where gcc.exe >nul 2>&1
if %errorlevel%==0 (
    echo [Build] Using MinGW-w64 ^(gcc.exe^)...
    gcc.exe -shared -O2 -s %EXTRA_FLAGS% -o "dist\UsbTrayEjectFix.dll" "src\UsbTrayEjectFix.c" -luser32 -lkernel32
    goto :done
)

where clang.exe >nul 2>&1
if %errorlevel%==0 (
    echo [Build] Using Clang ^(clang.exe^)...
    clang.exe -shared -O2 %EXTRA_FLAGS% -o "dist\UsbTrayEjectFix.dll" "src\UsbTrayEjectFix.c" -luser32 -lkernel32
    goto :done
)

where cl.exe >nul 2>&1
if %errorlevel%==0 (
    echo [Build] Using MSVC ^(cl.exe^)...
    cl.exe /nologo /O2 /LD %EXTRA_FLAGS% "src\UsbTrayEjectFix.c" /Fe:"dist\UsbTrayEjectFix.dll" user32.lib kernel32.lib
    del /q UsbTrayEjectFix.obj UsbTrayEjectFix.exp UsbTrayEjectFix.lib 2>nul
    goto :done
)

echo [Error] No C compiler found ^(tcc.exe / gcc.exe / clang.exe / cl.exe^).
echo Tip: Install TinyCC via Python:  pip install tccbox
exit /b 1

:done
if %errorlevel% neq 0 (
    echo [Error] Build failed!
    exit /b %errorlevel%
)
echo [OK] Built: dist\UsbTrayEjectFix.dll
endlocal
