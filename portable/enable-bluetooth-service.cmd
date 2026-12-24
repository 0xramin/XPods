@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo Requesting Administrator privileges...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b %errorlevel%
)

if not exist "%~dp0XPods.Service.exe" (
    echo [ERROR] XPods.Service.exe not found in "%~dp0".
    pause
    exit /b 1
)

set "SVCDIR=%ProgramFiles%\XPods\Service"

if exist "C:\Program Files\USBip\usbip.exe" goto stage_and_install

if not exist "%~dp0deps\USBip-0.9.8.1-x64.exe" (
    echo [ERROR] usbip-win2 installer not found at "%~dp0deps\USBip-0.9.8.1-x64.exe".
    echo Run native\fetch-usbip.ps1 or install usbip-win2 0.9.8.1 manually, then run this script again.
    pause
    exit /b 1
)

echo Installing usbip-win2 driver (required for AirPods Bluetooth AAP channel)...
"%~dp0deps\USBip-0.9.8.1-x64.exe" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /MERGETASKS="!desktopicon"
if not exist "C:\Program Files\USBip\usbip.exe" (
    echo [ERROR] usbip-win2 installation did not complete. Check Windows permissions and try again.
    pause
    exit /b 1
)

call :stage_service
if errorlevel 1 (
    pause
    exit /b 1
)

echo Registering XPodsService (will start after Windows restarts)...
"%SVCDIR%\XPods.Service.exe" --install --no-start
if errorlevel 1 (
    echo [ERROR] Failed to register XPodsService.
    pause
    exit /b 1
)

echo.
echo [DONE] usbip-win2 and XPodsService are installed.
echo Please RESTART WINDOWS once so the usbip-win2 driver loads, then open XPods.exe.
echo.
pause
exit /b 0

:stage_and_install
call :stage_service
if errorlevel 1 (
    pause
    exit /b 1
)

echo Registering and starting XPodsService...
"%SVCDIR%\XPods.Service.exe" --install
if errorlevel 1 (
    echo [ERROR] Failed to install or start XPodsService.
    pause
    exit /b 1
)

echo.
echo [DONE] XPodsService is installed and running. You can now open XPods.exe.
echo.
pause
exit /b 0

:stage_service
echo Copying service binary to "%SVCDIR%"...
if not exist "%SVCDIR%" mkdir "%SVCDIR%"
if errorlevel 1 (
    echo [ERROR] Could not create "%SVCDIR%".
    exit /b 1
)
icacls "%SVCDIR%" /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" "*S-1-5-32-544:(OI)(CI)F" "*S-1-5-32-545:(OI)(CI)RX" >nul
if errorlevel 1 (
    echo [ERROR] Failed to restrict permissions on "%SVCDIR%".
    exit /b 1
)
copy /y "%~dp0XPods.Service.exe" "%SVCDIR%\XPods.Service.exe" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy XPods.Service.exe to "%SVCDIR%".
    exit /b 1
)
if exist "%~dp0xpods_native.dll" (
    copy /y "%~dp0xpods_native.dll" "%SVCDIR%\xpods_native.dll" >nul
    if errorlevel 1 (
        echo [ERROR] Failed to copy xpods_native.dll to "%SVCDIR%".
        exit /b 1
    )
)
exit /b 0
