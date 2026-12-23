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

if exist "C:\Program Files\USBip\usbip.exe" goto install_and_start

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

echo Registering XPodsService (will start after Windows restarts)...
"%~dp0XPods.Service.exe" --install --no-start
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

:install_and_start
echo Registering and starting XPodsService...
"%~dp0XPods.Service.exe" --install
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
