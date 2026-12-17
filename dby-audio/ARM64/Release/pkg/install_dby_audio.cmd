@echo off
title DBY-W09 Audio v1.0.0.8 (VA_MACRO FS_GEN/SWR_CTRL + WCD938x 9.6MHz) Installer
echo ============================================================
echo   Huawei MatePad 11 (DBY-W09) Audio v1.0.0.8 Installer
echo ============================================================
net session >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Please right-click and "Run as administrator"!
    pause
    exit /b 1
)
set SRC=%~dp0

echo [1/3] Adding dby-audio v1.0.0.8 driver package...
pnputil /add-driver "%SRC%dby-audio.inf" /install
pnputil /scan-devices

echo [2/3] Waiting 6s for ADSP + 4xTFA9874 + WCD938x mic init...
ping 127.0.0.1 -n 7 >nul

echo [3/3] Diagnostics:
if exist "C:\Windows\Temp\dby_audio_diag.txt" (
    echo === C:\Windows\Temp\dby_audio_diag.txt ===
    type "C:\Windows\Temp\dby_audio_diag.txt"
)
echo ============================================================
echo   If hot-restart timed out on apr_audio_svc, reboot once
echo   so v1.0.0.8 cold-starts cleanly, then test Mic!
echo ============================================================
pause
