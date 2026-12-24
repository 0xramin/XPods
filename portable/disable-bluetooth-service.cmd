@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if errorlevel 1 (
    echo Requesting Administrator privileges...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs"
    exit /b %errorlevel%
)

echo Stopping XPods.exe from this folder (if running)...
powershell -NoProfile -NonInteractive -Command "$dir = (Get-Item -LiteralPath '%~dp0').FullName.TrimEnd('\'); Get-Process XPods -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($dir + '\', [StringComparison]::OrdinalIgnoreCase) } | ForEach-Object { $_.Kill(); $_.WaitForExit(10000) | Out-Null }"

set "SVCDIR=%ProgramFiles%\XPods\Service"
set "SVCEXE=%SVCDIR%\XPods.Service.exe"
if not exist "%SVCEXE%" set "SVCEXE=%~dp0XPods.Service.exe"

if not exist "%SVCEXE%" (
    echo [ERROR] XPods.Service.exe not found in "%SVCDIR%" or "%~dp0".
    pause
    exit /b 1
)

echo Uninstalling XPodsService and restoring native Windows Bluetooth driver...
"%SVCEXE%" --uninstall
if errorlevel 1 (
    echo [WARN] --uninstall returned an error; attempting --restore-native...
    "%SVCEXE%" --restore-native
    if errorlevel 1 (
        echo [ERROR] Failed to restore native Bluetooth driver.
        pause
        exit /b 1
    )
)

if exist "%SVCDIR%" rmdir /s /q "%SVCDIR%" >nul 2>&1

echo.
echo [DONE] XPodsService removed and Bluetooth restored to Windows' own driver.
echo.
pause
exit /b 0
