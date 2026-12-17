@echo off
title DBY-W09 Touch v1.0.0.5 (Backlight + PowerKey + VolKeys) Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) dby-touch v1.0.0.5 Installer
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and Run as administrator!
    pause
    exit /b 1
)
set SRC=%~dp0
pnputil /add-driver "%SRC%dby-touch.inf" /install
pnputil /restart-device "ACPI\DBYT3652\0" >nul 2>&1
pnputil /scan-devices
copy /Y "%SRC%dby-brightness.ps1" "C:\Windows\dby-brightness.ps1" >nul
ping 127.0.0.1 -n 4 >nul
powershell -NoProfile -ExecutionPolicy Bypass -File "C:\Windows\dby-brightness.ps1" -Info
powershell -NoProfile -Command "Get-Content 'C:\Windows\Temp\dby_touch_diag.txt' -Tail 8"
pause